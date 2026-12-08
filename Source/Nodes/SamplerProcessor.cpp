#include "SamplerProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // Exponential fall landing exactly on 0.
    // fallFloor is literal, avoiding static init.
    // SamplerNode.tsx's exponentialFall() mirrors this.
    constexpr float fallCurvature = 3.0f;
    constexpr float fallFloor = 0.049787068f;

    inline float exponentialFall (float x) noexcept
    {
        return (std::exp (-fallCurvature * x) - fallFloor) / (1.0f - fallFloor);
    }

    // 4-point Catmull-Rom Hermite.
    inline float hermite (float ym1, float y0, float y1, float y2, float f) noexcept
    {
        const float c1 = 0.5f * (y1 - ym1);
        const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * f + c2) * f + c1) * f + y0;
    }
}

std::vector<ParamDescriptor> SamplerProcessor::makeAddedParams()
{
    constexpr bool stepped = true;
    std::vector<ParamDescriptor> params {
        { gateParamId, "Gate", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped },
        { loopFadeParamId, "Loop Fade", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped },
        { loopFadeTimeParamId, "Fade Time", 20.0f, { 0.0f, 1000.0f }, true },
        // Integer knobs, not `stepped` selects.
        { rootParamId, "Root", (float) rootNote, { 0.0f, 127.0f }, true },
        { velocityParamId, "Velocity", 1.0f, { 0.0f, 1.0f }, true },
        { bendRangeParamId, "Bend Range", 2.0f, { 0.0f, 24.0f }, true },
        { loopStartParamId, "Loop Start", 0.0f, { 0.0f, 1.0f }, true },
        { loopEndParamId, "Loop End", 1.0f, { 0.0f, 1.0f }, true },
        { reverseParamId, "Reverse", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped },
    };
    // Fix resetValue for nonzero defaults on backfill.
    for (auto& p : params)
        p.resetValue = p.defaultValue;
    return params;
}

SamplerProcessor::SamplerProcessor()
    : NodeProcessorBase (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void SamplerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    gain.prepare (sampleRate, samplesPerBlock);
    pan.prepare (sampleRate, samplesPerBlock);
    tune.prepare (sampleRate, samplesPerBlock);

    for (auto& v : voices)
        v = Voice {};

    sustainPedalDown = false;
    stealFadeSamples = juce::jmax (1, juce::roundToInt (stealFadeSeconds * sampleRate));

    pitchWheel = 0.0f;
    bendSemitones.reset (sampleRate, bendSmoothSeconds);
    bendSemitones.setCurrentAndTargetValue (0.0f);
    appliedRoot = rootNoteValue.load (std::memory_order_relaxed);
    appliedReverse = reverseEnabled.load (std::memory_order_relaxed);
}

double SamplerProcessor::noteRatioFor (int note) const noexcept
{
    return std::pow (2.0, (double) (note - appliedRoot) / 12.0);
}

void SamplerProcessor::releaseResources() {}

void SamplerProcessor::setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate)
{
    auto& slot = samples.writeBuffer();
    slot.buffer = std::move (buffer);
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    samples.publish();
}

void SamplerProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case gainParamId:    gain.setTargetDecibels (value, gainRange); break;
        case panParamId:     pan.setTargetValue (juce::jlimit (-1.0f, 1.0f, value)); break;
        case attackParamId:  attackMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case decayParamId:   decayMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case sustainParamId: sustainLevel.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case releaseParamId: releaseMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case tuneParamId:    tune.setTargetValue (juce::jlimit (-24.0f, 24.0f, value)); break;
        case startParamId:   startFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case endParamId:     endFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case loopParamId:    loopEnabled.store (value >= 0.5f); break;
        case oneShotParamId: oneShotEnabled.store (value >= 0.5f); break;
        case gateParamId:    gateEnabled.store (value >= 0.5f); break;
        case loopFadeParamId:     loopFadeEnabled.store (value >= 0.5f); break;
        case loopFadeTimeParamId: loopFadeMs.store (juce::jlimit (0.0f, 1000.0f, value)); break;
        case rootParamId:      rootNoteValue.store (juce::jlimit (0, 127, juce::roundToInt (value))); break;
        case velocityParamId:  velocityAmount.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case bendRangeParamId: bendRange.store ((float) juce::jlimit (0, 24, juce::roundToInt (value))); break;
        case loopStartParamId: loopStartFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case loopEndParamId:   loopEndFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case reverseParamId:   reverseEnabled.store (value >= 0.5f); break;
        default: break;
    }
}

void SamplerProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    switch (paramId)
    {
        case gainParamId: gain.pushRampDecibels (values, numSamples, gainRange); break;
        case panParamId:  pan.pushRamp (values, numSamples); break;
        case tuneParamId: tune.pushRamp (values, numSamples); break;
        default:          ParameterizedNode::setParamValueRamp (paramId, values, numSamples); break;
    }
}

void SamplerProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case gainParamId: gain.setModulationMode (mode); break;
        case panParamId:  pan.setModulationMode (mode); break;
        case tuneParamId: tune.setModulationMode (mode); break;
        default: break;
    }
}

void SamplerProcessor::startRelease (Voice& v)
{
    v.phase = EnvelopePhase::Release;
    v.stageProgress = 0.0f;
    v.releaseStartLevel = v.envelopeLevel;
    v.heldByPedal = false;
}

void SamplerProcessor::startTail (Voice& v)
{
    // Hand the current sound to the declick tail.
    if (! v.active || v.lastGain <= 0.0f)
        return;

    v.tailActive = true;
    v.tailOneShot = v.oneShot;
    v.tailPosition = v.position;
    v.tailNoteRatio = v.noteRatio;
    v.tailGain = v.lastGain;
    v.tailSamplesLeft = stealFadeSamples;
}

void SamplerProcessor::handleNoteOn (int note, float velocityGain, double startSample, bool oneShot, bool gate)
{
    // Same pitch retriggers in place, avoiding doubles.
    // Else free, then oldest releasing, then oldest.
    Voice* target = nullptr;

    for (auto& v : voices)
        if (v.active && v.note == note) { target = &v; break; }

    if (target == nullptr)
        for (auto& v : voices)
            if (! v.active) { target = &v; break; }

    if (target == nullptr)
    {
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto& v : voices)
            if (v.phase == EnvelopePhase::Release && v.voiceOrder < oldest) { oldest = v.voiceOrder; target = &v; }
    }

    if (target == nullptr)
    {
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto& v : voices)
            if (v.voiceOrder < oldest) { oldest = v.voiceOrder; target = &v; }
    }

    if (target == nullptr)
        return;

    startTail (*target);

    target->active = true;
    target->note = note;
    // Caller clamps start before End.
    target->position = startSample;
    target->velocityGain = velocityGain;
    target->phase = EnvelopePhase::Attack;
    target->envelopeLevel = 0.0f;
    target->stageProgress = 0.0f;
    target->releaseStartLevel = 0.0f;
    target->lastGain = 0.0f;
    target->oneShot = oneShot;
    target->gate = gate;
    target->heldByPedal = false;
    target->voiceOrder = ++nextVoiceOrder;
    target->noteRatio = noteRatioFor (note);
}

void SamplerProcessor::handleNoteOff (int note)
{
    for (auto& v : voices)
    {
        if (! v.active || v.note != note || v.phase == EnvelopePhase::Release)
            continue;

        // One-Shot Trigger ignores note-off.
        if (v.oneShot && ! v.gate)
            continue;

        if (sustainPedalDown)
            v.heldByPedal = true;
        else
            startRelease (v);
    }
}

void SamplerProcessor::handleSustainPedal (bool down)
{
    sustainPedalDown = down;

    if (! down)
        for (auto& v : voices)
            if (v.active && v.heldByPedal)
                startRelease (v);
}

void SamplerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    // Claimed once per block.
    const bool sampleChanged = samples.acquireLatest();

    // A shorter new sample invalidates positions: silence.
    if (sampleChanged)
    {
        for (auto& v : voices)
        {
            v.active = false;
            v.tailActive = false;
        }
    }

    const auto& slot = samples.readBuffer();
    const int sampleLength = slot.buffer.getNumSamples();
    const int sampleChannels = slot.buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int outChannels = buffer.getNumChannels();
    const bool loop = loopEnabled.load (std::memory_order_relaxed);
    const bool oneShot = oneShotEnabled.load (std::memory_order_relaxed);
    const bool gate = gateEnabled.load (std::memory_order_relaxed);
    const float start = juce::jlimit (0.0f, 1.0f, startFraction.load (std::memory_order_relaxed));
    const float end = juce::jlimit (0.0f, 1.0f, endFraction.load (std::memory_order_relaxed));
    const bool reverse = reverseEnabled.load (std::memory_order_relaxed);

    // Root moved: retune ringing voices.
    if (const int root = rootNoteValue.load (std::memory_order_relaxed); root != appliedRoot)
    {
        appliedRoot = root;
        for (auto& v : voices)
            if (v.active)
                v.noteRatio = noteRatioFor (v.note);
    }

    // Reverse flipped: mirror ringing positions.
    if (reverse != appliedReverse)
    {
        appliedReverse = reverse;
        const double last = (double) juce::jmax (0, sampleLength - 1);
        for (auto& v : voices)
        {
            v.position = juce::jmax (0.0, last - v.position);
            v.tailPosition = juce::jmax (0.0, last - v.tailPosition);
        }
    }

    // Play window, at least one sample long.
    const double endSample = sampleLength > 0
                                 ? juce::jlimit (1.0, (double) sampleLength, (double) end * sampleLength)
                                 : 0.0;
    const double playStartSample = sampleLength > 0
                                       ? juce::jlimit (0.0, endSample - 1.0, (double) start * sampleLength)
                                       : 0.0;

    // Sustain loop, at least one sample long.
    const double loopStartSample = sampleLength > 0
                                       ? juce::jlimit (playStartSample, endSample - 1.0,
                                                       (double) loopStartFraction.load (std::memory_order_relaxed) * sampleLength)
                                       : 0.0;
    const double loopEndSample = sampleLength > 0
                                     ? juce::jlimit (loopStartSample + 1.0, endSample,
                                                     (double) loopEndFraction.load (std::memory_order_relaxed) * sampleLength)
                                     : 0.0;
    const double loopSpan = loopEndSample - loopStartSample;

    // Stages are durations; 0 s completes immediately.
    const double sr = currentSampleRate;
    const auto incFor = [sr] (double seconds) { return seconds > 0.0 ? (float) (1.0 / (seconds * sr)) : 1.0f; };

    const double attackSec = attackMs.load (std::memory_order_relaxed) / 1000.0;
    const double decaySec = decayMs.load (std::memory_order_relaxed) / 1000.0;
    const float sustain = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const double releaseSec = releaseMs.load (std::memory_order_relaxed) / 1000.0;
    const float attackInc = incFor (attackSec);
    const float decayInc = incFor (decaySec);
    const float releaseInc = incFor (juce::jmax (releaseSec, minReleaseSeconds));

    // End fades, in output samples.
    const double declickSamples = juce::jmax (1.0, endDeclickSeconds * sr);
    const double fadeOutSamples = juce::jmax (declickSamples, releaseSec * sr);

    // Loop Fade in source samples, capped at half the loop.
    const double fadeLength = loop && loopFadeEnabled.load (std::memory_order_relaxed)
                                  ? juce::jmin ((double) loopFadeMs.load (std::memory_order_relaxed) / 1000.0
                                                    * slot.sourceSampleRate,
                                                loopSpan * 0.5)
                                  : 0.0;
    const bool crossfading = fadeLength >= 1.0;
    const double fadeStart = loopEndSample - fadeLength;
    const double wrapShift = crossfading ? juce::jmax (0.0, fadeLength - loopStartSample) : 0.0;
    const double wrapStart = loopStartSample + wrapShift;
    const double wrapPeriod = loopEndSample - wrapStart;
    // Fade-in material lands on wrapStart at Loop End.
    const double crossfadeOffset = loopSpan - wrapShift;

    const auto wrapIntoLoop = [wrapStart, wrapPeriod] (double position)
    {
        return wrapStart + std::fmod (position - wrapStart, wrapPeriod);
    };

    // First whole index at or past Loop End.
    const int firstPastLoop = (int) std::ceil (loopEndSample);
    const int wrapIndex = (int) wrapStart;
    const int lastIndex = sampleLength - 1;
    const int chR = juce::jmin (1, sampleChannels - 1);
    const float* srcL = sampleLength > 0 ? slot.buffer.getReadPointer (0) : nullptr;
    const float* srcR = sampleLength > 0 ? slot.buffer.getReadPointer (chR) : nullptr;

    // Hermite read in mirrored coordinates when reversed.
    // `wraps` interpolates toward the wrap point.
    const auto readRaw = [&] (double position, bool wraps, float& outL, float& outR)
    {
        const int p0 = juce::jlimit (0, lastIndex, (int) position);
        const float frac = juce::jlimit (0.0f, 1.0f, (float) (position - (double) p0));

        const auto at = [&] (int k)
        {
            if (wraps && k >= firstPastLoop)
                k = wrapIndex + (k - firstPastLoop);
            k = juce::jlimit (0, lastIndex, k);
            return reverse ? lastIndex - k : k;
        };

        const int im1 = at (p0 - 1), i0 = at (p0), i1 = at (p0 + 1), i2 = at (p0 + 2);
        outL = hermite (srcL[im1], srcL[i0], srcL[i1], srcL[i2], frac);
        outR = hermite (srcR[im1], srcR[i0], srcR[i1], srcR[i2], frac);
    };

    // readRaw plus the loop crossfade.
    const auto readFrame = [&] (double position, bool wraps, float& outL, float& outR)
    {
        readRaw (position, wraps, outL, outR);

        if (! (wraps && crossfading && position >= fadeStart))
            return;

        const float w = juce::jlimit (0.0f, 1.0f, (float) ((position - fadeStart) / fadeLength));
        const float fadeOutGain = std::cos (w * juce::MathConstants<float>::halfPi);
        const float fadeInGain = std::sin (w * juce::MathConstants<float>::halfPi);

        float inL = 0.0f, inR = 0.0f;
        readRaw (position - crossfadeOffset, false, inL, inR);
        outL = outL * fadeOutGain + inL * fadeInGain;
        outR = outR * fadeOutGain + inR * fadeInGain;
    };

    // Velocity amount, 0 ignores velocity.
    const float velocityDepth = juce::jlimit (0.0f, 1.0f, velocityAmount.load (std::memory_order_relaxed));
    const float bendSpan = bendRange.load (std::memory_order_relaxed);
    bendSemitones.setTargetValue (pitchWheel * bendSpan);

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    gain.beginBlock();
    pan.beginBlock();
    tune.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate events: batching doubled
        // same-pitch notes, worse at high BPM.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
            {
                const float velocityGain = 1.0f - velocityDepth * (1.0f - msg.getFloatVelocity());
                handleNoteOn (msg.getNoteNumber(), velocityGain, playStartSample, oneShot, gate);
            }
            else if (msg.isNoteOff())
            {
                handleNoteOff (msg.getNoteNumber());
            }
            else if (msg.isPitchWheel())
            {
                // 8192 is centre.
                pitchWheel = juce::jlimit (-1.0f, 1.0f, (float) (msg.getPitchWheelValue() - 8192) / 8192.0f);
                bendSemitones.setTargetValue (pitchWheel * bendSpan);
            }
            else if (msg.isSustainPedalOn())
            {
                handleSustainPedal (true);
            }
            else if (msg.isSustainPedalOff() || msg.isResetAllControllers())
            {
                handleSustainPedal (false);
                if (msg.isResetAllControllers())
                {
                    pitchWheel = 0.0f;
                    bendSemitones.setTargetValue (0.0f);
                }
            }
            else if (msg.isAllNotesOff())
            {
                for (auto& v : voices)
                    if (v.active && v.phase != EnvelopePhase::Release)
                        startRelease (v);
            }
            else if (msg.isAllSoundOff())
            {
                for (auto& v : voices)
                {
                    startTail (v);
                    v.active = false;
                }
            }
            ++midiIt;
        }

        const auto bend = bendSemitones.getNextValue();

        if (sampleLength == 0)
            continue;   // nothing loaded: notes tracked, silent

        const auto g = gain.getNextValue();
        const auto p = pan.getNextValue();
        const auto t = tune.getNextValue() + bend;

        // Same linear-balance formula as PanProcessor.
        // Its simplification is reused deliberately.
        const auto leftGain = g * (1.0f - juce::jmax (0.0f, p));
        const auto rightGain = g * (1.0f + juce::jmin (0.0f, p));
        const double rateRatio = std::pow (2.0, (double) t / 12.0) * (slot.sourceSampleRate / currentSampleRate);

        float mixL = 0.0f;
        float mixR = 0.0f;

        for (auto& v : voices)
        {
            if (v.tailActive)
            {
                const bool tailLoops = loop && ! v.tailOneShot;
                float sL = 0.0f, sR = 0.0f;
                readFrame (v.tailPosition, tailLoops, sL, sR);
                const float tailGain = v.tailGain * (float) v.tailSamplesLeft / (float) stealFadeSamples;
                mixL += sL * tailGain;
                mixR += sR * tailGain;

                v.tailPosition += rateRatio * v.tailNoteRatio;
                if (v.tailPosition >= (tailLoops ? loopEndSample : endSample))
                {
                    if (tailLoops)
                        v.tailPosition = wrapIntoLoop (v.tailPosition);
                    else
                        v.tailActive = false;
                }
                if (--v.tailSamplesLeft <= 0)
                    v.tailActive = false;
            }

            if (! v.active)
                continue;

            // One-Shot never loops.
            const bool voiceLoops = loop && ! v.oneShot;
            const double voiceEnd = voiceLoops ? loopEndSample : endSample;

            // Knob drags may strand voices past the window.
            if (v.position >= voiceEnd)
            {
                if (voiceLoops)
                {
                    v.position = wrapIntoLoop (v.position);
                }
                else
                {
                    startTail (v);
                    v.active = false;
                    continue;
                }
            }

            if (v.phase == EnvelopePhase::Attack)
            {
                // Linear in both modes. Attack, or One-Shot Fade In.
                v.stageProgress += attackInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.envelopeLevel = 1.0f;
                    v.stageProgress = 0.0f;
                    v.phase = v.oneShot ? EnvelopePhase::Sustain : EnvelopePhase::Decay;
                }
                else
                {
                    v.envelopeLevel = v.stageProgress;
                }
            }
            else if (v.phase == EnvelopePhase::Decay)
            {
                // Live Sustain, so drags bend, not jump.
                v.stageProgress += decayInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.envelopeLevel = sustain;
                    v.phase = EnvelopePhase::Sustain;
                }
                else
                {
                    v.envelopeLevel = sustain + (1.0f - sustain) * exponentialFall (v.stageProgress);
                }
            }
            else if (v.phase == EnvelopePhase::Sustain)
            {
                // Tracks live Sustain. One-Shot holds full.
                v.envelopeLevel = v.oneShot ? 1.0f : sustain;
            }
            else if (v.phase == EnvelopePhase::Release)
            {
                // Classic exponential, One-Shot linear.
                v.stageProgress += releaseInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.active = false;
                    continue;
                }
                v.envelopeLevel = v.releaseStartLevel
                                  * (v.oneShot ? 1.0f - v.stageProgress : exponentialFall (v.stageProgress));
            }

            // Root keytracking, Tune, bend and rate ratio.
            const double playbackRate = rateRatio * v.noteRatio;

            float endFade = 1.0f;
            if (! voiceLoops)
            {
                const double remaining = (endSample - v.position) / playbackRate;
                const double fadeLength = v.oneShot ? fadeOutSamples : declickSamples;
                if (remaining < fadeLength)
                    endFade = (float) juce::jmax (0.0, remaining / fadeLength);
            }

            const float voiceGain = v.velocityGain * v.envelopeLevel * endFade;
            v.lastGain = voiceGain;

            float sL = 0.0f, sR = 0.0f;
            readFrame (v.position, voiceLoops, sL, sR);
            mixL += sL * voiceGain;
            mixR += sR * voiceGain;

            v.position += playbackRate;
            if (v.position >= voiceEnd)
            {
                if (voiceLoops)
                    v.position = wrapIntoLoop (v.position);
                else
                    v.active = false;
            }
        }

        if (outChannels > 0) buffer.setSample (0, i, mixL * leftGain);
        if (outChannels > 1) buffer.setSample (1, i, mixR * rightGain);
    }

    // Playhead of the newest active voice, else -1.
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && (newest == nullptr || v.voiceOrder > newest->voiceOrder))
            newest = &v;

    currentPlaybackFraction.store (newest != nullptr && sampleLength > 0
                                        ? (float) (newest->position / (double) sampleLength)
                                        : -1.0f,
                                    std::memory_order_relaxed);
}

} // namespace loom
