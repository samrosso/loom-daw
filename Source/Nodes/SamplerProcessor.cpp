#include "SamplerProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // Shape of Decay and Release: an exponential fall from 1 at x=0, rescaled
    // so it lands exactly on 0 at x=1 (a pure exponential never would). That
    // keeps each stage's time a true duration while reading like the curved
    // envelopes Ableton's instruments draw by default rather than a straight
    // line. fallFloor is std::exp (-fallCurvature), spelled out as a literal
    // so nothing on the audio thread pays for a static initializer.
    // ui/src/nodes/SamplerNode.tsx's exponentialFall() mirrors this exactly.
    constexpr float fallCurvature = 3.0f;
    constexpr float fallFloor = 0.049787068f;

    inline float exponentialFall (float x) noexcept
    {
        return (std::exp (-fallCurvature * x) - fallFloor) / (1.0f - fallFloor);
    }

    // 4-point cubic Hermite (Catmull-Rom) through y0..y1 at f in [0, 1),
    // ym1 and y2 being the outer neighbours. See the interpolation DESIGN
    // NOTE in SamplerProcessor.h.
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
        // Root and Bend Range are whole numbers but not `stepped`: a stepped
        // param renders as a select, and 128 notes don't belong in one. The
        // UI draws them as integer knobs and the engine rounds.
        { rootParamId, "Root", (float) rootNote, { 0.0f, 127.0f }, true },
        { velocityParamId, "Velocity", 1.0f, { 0.0f, 1.0f }, true },
        { bendRangeParamId, "Bend Range", 2.0f, { 0.0f, 24.0f }, true },
        { loopStartParamId, "Loop Start", 0.0f, { 0.0f, 1.0f }, true },
        { loopEndParamId, "Loop End", 1.0f, { 0.0f, 1.0f }, true },
        { reverseParamId, "Reverse", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped },
    };
    // A backfilled param keeps whatever resetValue it is written with, and
    // Root's, Velocity's, Loop End's and Fade Time's are not 0. Same fix as
    // CurveLfoProcessor::makeOneShotParams.
    for (auto& p : params)
        p.resetValue = p.defaultValue;
    return params;
}

SamplerProcessor::SamplerProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo()))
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
    // Hands whatever this voice is sounding right now to its own declick
    // tail - see this class's doc comment. A voice that was silent anyway
    // (or never rendered) has nothing to fade.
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
    // Retrigger in place if this pitch already has an active voice (still
    // ringing out a Release tail, or a note-off never arrived before the
    // next note-on for the same pitch) - reusing that same voice, rather
    // than layering a fresh one underneath it, is what stops the old
    // voice's fade-out and the new voice's attack summing into an audible
    // doubled/phased transient right at the new note's start. Otherwise
    // prefer a free voice; failing that, steal the oldest voice already in
    // Release, then the oldest overall - far more useful for an instrument
    // than dropping the new note. Whatever the reused voice was still
    // sounding goes out through its declick tail (startTail) instead of
    // being cut dead.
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
    // Start position is computed by the caller (processBlock, from the Start
    // and End knobs together) and already clamped to sit at least one sample
    // before the End point, so a fully-right Start knob still speaks instead
    // of triggering an already-finished voice.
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

        // One-Shot in Trigger mode ignores note-off entirely - see this
        // class's doc comment. Gate mode releases like Classic does.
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

    // The latest slot is claimed once and held for the whole block - same
    // precedent as PianoRollProcessor::processBlock.
    const bool sampleChanged = samples.acquireLatest();

    // A freshly loaded sample can be shorter than the one every ringing
    // voice's position was measured against, so reading on would index past
    // the new buffer's end. A sample load is a rare, user-triggered event:
    // silencing what was ringing is the safe answer.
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

    // Root moved: retune every ringing voice to it, so a held note follows
    // the knob instead of keeping the pitch it was struck at.
    if (const int root = rootNoteValue.load (std::memory_order_relaxed); root != appliedRoot)
    {
        appliedRoot = root;
        for (auto& v : voices)
            if (v.active)
                v.noteRatio = noteRatioFor (v.note);
    }

    // Reverse flipped: mirror every ringing position into the other
    // direction's coordinates, so the voice carries on from the same source
    // sample. See the Reverse paragraph in SamplerProcessor.h.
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

    // The play window [playStartSample, endSample): a voice begins at
    // playStartSample, and at endSample frees itself when it isn't looping.
    // endSample is held one sample above playStartSample at minimum, so a
    // Start knob past the End knob collapses the window to a thin sliver
    // that still speaks rather than a silent note. Both are 0 when nothing
    // is loaded (guarded by sampleLength == 0 below).
    const double endSample = sampleLength > 0
                                 ? juce::jlimit (1.0, (double) sampleLength, (double) end * sampleLength)
                                 : 0.0;
    const double playStartSample = sampleLength > 0
                                       ? juce::jlimit (0.0, endSample - 1.0, (double) start * sampleLength)
                                       : 0.0;

    // The sustain loop [loopStartSample, loopEndSample), clamped inside the
    // play window and at least one sample long, so loopSpan is always >= 1.
    const double loopStartSample = sampleLength > 0
                                       ? juce::jlimit (playStartSample, endSample - 1.0,
                                                       (double) loopStartFraction.load (std::memory_order_relaxed) * sampleLength)
                                       : 0.0;
    const double loopEndSample = sampleLength > 0
                                     ? juce::jlimit (loopStartSample + 1.0, endSample,
                                                     (double) loopEndFraction.load (std::memory_order_relaxed) * sampleLength)
                                     : 0.0;
    const double loopSpan = loopEndSample - loopStartSample;

    // Every stage time is a duration: progress runs 0..1 at 1/(seconds*sr)
    // per sample, and a 0-second stage completes on its first sample.
    const double sr = currentSampleRate;
    const auto incFor = [sr] (double seconds) { return seconds > 0.0 ? (float) (1.0 / (seconds * sr)) : 1.0f; };

    const double attackSec = attackMs.load (std::memory_order_relaxed) / 1000.0;
    const double decaySec = decayMs.load (std::memory_order_relaxed) / 1000.0;
    const float sustain = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const double releaseSec = releaseMs.load (std::memory_order_relaxed) / 1000.0;
    const float attackInc = incFor (attackSec);
    const float decayInc = incFor (decaySec);
    const float releaseInc = incFor (juce::jmax (releaseSec, minReleaseSeconds));

    // End-of-window fades, in output samples: a Classic voice with Loop off
    // only gets the short declick, a One-Shot voice gets its full Fade Out
    // (the Release knob), never shorter than that declick.
    const double declickSamples = juce::jmax (1.0, endDeclickSeconds * sr);
    const double fadeOutSamples = juce::jmax (declickSamples, releaseSec * sr);

    // Loop Fade, see this class's doc comment. All in source samples.
    // fadeLength is capped at half the loop, so wrapShift (the part of the
    // fade Start can't supply from before itself) stays under the loop's
    // own length and the wrap period stays positive.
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
    // Inside the fade zone, the fade-in material sits this far behind the
    // playing position: at Loop End it lands exactly on wrapStart, where
    // playback continues after the wrap.
    const double crossfadeOffset = loopSpan - wrapShift;

    const auto wrapIntoLoop = [wrapStart, wrapPeriod] (double position)
    {
        return wrapStart + std::fmod (position - wrapStart, wrapPeriod);
    };

    // The first whole index at or past Loop End. A wrapping read maps it,
    // and the one after, onto wrapStart and the one after that.
    const int firstPastLoop = (int) std::ceil (loopEndSample);
    const int wrapIndex = (int) wrapStart;
    const int lastIndex = sampleLength - 1;
    const int chR = juce::jmin (1, sampleChannels - 1);
    const float* srcL = sampleLength > 0 ? slot.buffer.getReadPointer (0) : nullptr;
    const float* srcR = sampleLength > 0 ? slot.buffer.getReadPointer (chR) : nullptr;

    // Cubic Hermite stereo read at a fractional position, in Reverse's
    // mirrored coordinates when it's on. With `wraps`, neighbours past Loop
    // End come from the wrap point, so a loop's seam interpolates toward
    // where playback actually goes next rather than toward audio past it.
    // Mono source -> both ears read channel 0.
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

    // readRaw plus, for a looping read inside the fade zone, the equal-power
    // crossfade into the audio leading up to the wrap point.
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

    // Velocity amount: 0 plays every note at full level, 1 scales level by
    // velocity outright (what the Sampler always did before the param).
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
        // Apply MIDI events at their own sample-accurate offset rather than
        // batching the whole block's events at sample 0 (what the old code
        // did, reading the buffer with a single `for (metadata : midi)`
        // pass before any audio rendered). Batching collapses a note-off
        // and a later, genuinely separate note-on of the same pitch into
        // the same instant: handleNoteOn's same-pitch retrigger (see its
        // own comment) then fires immediately instead of at its real
        // offset, so the new voice plays through the gap - or the release
        // tail - that should have separated the two, which is heard as the
        // note doubling up rather than one clean attack. Denser patterns
        // (more MIDI events land inside a single fixed-size block, which
        // just means higher BPM) hit this far more often. A hosted plugin
        // doesn't have this problem since JUCE hands it the same per-event
        // sample positions and a well-behaved plugin acts on them.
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
                // 8192 is centre. Dividing both halves by 8192 leaves the top
                // one step short of a full bend, which nobody can hear.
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
            continue;   // nothing loaded yet - notes above are still tracked, just silent until a sample lands

        const auto g = gain.getNextValue();
        const auto p = pan.getNextValue();
        const auto t = tune.getNextValue() + bend;

        // Same linear-balance formula as PanProcessor (documented
        // simplification there, reused here for consistency).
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

            // Loop is meaningless for a One-Shot voice - see this class's
            // doc comment.
            const bool voiceLoops = loop && ! v.oneShot;
            const double voiceEnd = voiceLoops ? loopEndSample : endSample;

            // A Start/End or loop-point drag, or a Loop toggle, can leave a
            // ringing voice already past where it should wrap or stop.
            // Resolve that before reading so the position never indexes past
            // what the window allows.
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
                // Linear in both modes - Attack in Classic, Fade In in One-Shot.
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
                // Recomputed from the live Sustain knob every sample, so a
                // drag mid-decay bends the curve instead of jumping.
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
                // A level, not a ramp - tracks the live Sustain knob
                // directly so dragging it during a held note is heard
                // immediately rather than only on the next trigger. A
                // One-Shot voice has no Decay/Sustain and holds full level.
                v.envelopeLevel = v.oneShot ? 1.0f : sustain;
            }
            else if (v.phase == EnvelopePhase::Release)
            {
                // Classic: the same exponential fall Decay uses. One-Shot:
                // Gate mode's Fade Out, linear like its Fade In.
                v.stageProgress += releaseInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.active = false;
                    continue;
                }
                v.envelopeLevel = v.releaseStartLevel
                                  * (v.oneShot ? 1.0f - v.stageProgress : exponentialFall (v.stageProgress));
            }

            // Root-relative keytracking (the Root param, MIDI 60 / "C3" by
            // default - see this class's own doc comment) times Tune plus
            // pitch bend, times source-rate/host-rate - one playback ratio.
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

    // UI playhead readout — see getCurrentPlaybackFraction()'s doc comment.
    // Picks the newest-triggered still-active voice by voiceOrder; -1 when
    // none is active or nothing is loaded.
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
