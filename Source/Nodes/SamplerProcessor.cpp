#include "SamplerProcessor.h"

#include "DspCoefficients.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    using dspcoeff::exponentialFall;

    // 4-point Catmull-Rom Hermite.
    inline float hermite (float ym1, float y0, float y1, float y2, float f) noexcept
    {
        const float c1 = 0.5f * (y1 - ym1);
        const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * f + c2) * f + c1) * f + y0;
    }

    // 4K+3 taps, so every other tap is zero.
    constexpr int halfBandTaps = 95;
    constexpr int halfBandCentre = halfBandTaps / 2;
    // Mips stop once a level gets this short.
    constexpr int minMipSourceLength = 64;

    // Blackman-windowed sinc, cut at a quarter rate.
    const std::array<float, halfBandTaps>& halfBandKernel()
    {
        static const auto kernel = []
        {
            std::array<float, halfBandTaps> h {};
            const double pi = juce::MathConstants<double>::pi;
            double sum = 0.0;
            for (int n = 0; n < halfBandTaps; ++n)
            {
                const int k = n - halfBandCentre;
                const double sinc = k == 0 ? 0.5 : std::sin (pi * k / 2.0) / (pi * k);
                const double x = (double) n / (halfBandTaps - 1);
                const double w = 0.42 - 0.5 * std::cos (2.0 * pi * x) + 0.08 * std::cos (4.0 * pi * x);
                h[(size_t) n] = (float) (sinc * w);
                sum += sinc * w;
            }
            for (auto& t : h)
                t = (float) (t / sum);
            return h;
        }();
        return kernel;
    }

    // Output j centres on source 2j. Zero past the ends.
    void decimateHalf (const juce::AudioBuffer<float>& src, juce::AudioBuffer<float>& dst, int channels)
    {
        const int n = src.getNumSamples();
        const int out = (n + 1) / 2;
        dst.setSize (channels, out, false, false, true);
        const auto& h = halfBandKernel();

        for (int ch = 0; ch < channels; ++ch)
        {
            const float* s = src.getReadPointer (ch);
            float* d = dst.getWritePointer (ch);
            const auto at = [s, n] (int i) { return i >= 0 && i < n ? s[i] : 0.0f; };

            for (int j = 0; j < out; ++j)
            {
                const int c = 2 * j;
                float acc = h[(size_t) halfBandCentre] * s[c];
                const bool interior = c - halfBandCentre >= 0 && c + halfBandCentre < n;
                for (int k = 1; k <= halfBandCentre; k += 2)
                {
                    const float tap = h[(size_t) (halfBandCentre + k)];
                    acc += tap * (interior ? s[c + k] + s[c - k] : at (c + k) + at (c - k));
                }
                d[j] = acc;
            }
        }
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
        { voicesParamId, "Voices", (float) defaultVoices, { 1.0f, (float) maxVoices }, true },
        { voiceModeParamId, "Voice Mode", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, stepped },
        { glideParamId, "Glide", 0.0f, { 0.0f, maxGlideMs }, true },
        { glideModeParamId, "Glide Mode", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped },
        { keyLowParamId, "Key Low", 0.0f, { 0.0f, 127.0f }, true },
        { keyHighParamId, "Key High", 127.0f, { 0.0f, 127.0f }, true },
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

    numHeldNotes = 0;
    lastNoteOn = -1;
    newestVoice = nullptr;
    lastMonoPan = 2.0f;
    sustainPedalDown = false;
    stealFadeSamples = juce::jmax (1, juce::roundToInt (stealFadeSeconds * sampleRate));

    pitchWheel = 0.0f;
    bendSemitones.reset (sampleRate, bendSmoothSeconds);
    bendSemitones.setCurrentAndTargetValue (0.0f);
    appliedRoot = rootNoteValue.load (std::memory_order_relaxed);
    appliedReverse = reverseEnabled.load (std::memory_order_relaxed);
}

void SamplerProcessor::setVoicePitch (Voice& v, double pitch) const noexcept
{
    v.pitch = pitch;
    v.noteOctaves = (pitch - (double) appliedRoot) / 12.0;
    v.noteRatio = std::exp2 (v.noteOctaves);
}

// Glide 0 lands at once.
void SamplerProcessor::glideVoiceTo (Voice& v, int note, double fromPitch) noexcept
{
    v.note = note;
    const auto glideSamples = (int) std::round ((double) glideMs.load (std::memory_order_relaxed) * currentSampleRate / 1000.0);

    if (glideSamples <= 0 || fromPitch == (double) note)
    {
        v.glideSamplesLeft = 0;
        v.glideStep = 0.0;
        setVoicePitch (v, (double) note);
        return;
    }

    v.glideSamplesLeft = glideSamples;
    v.glideStep = ((double) note - fromPitch) / (double) glideSamples;
    setVoicePitch (v, fromPitch);
}

// Mono retrigger: back to Start, the tail hides the jump.
void SamplerProcessor::restartVoice (Voice& v, double startSample) noexcept
{
    startTail (v);
    v.position = startSample;
    v.phase = EnvelopePhase::Attack;
    v.envelopeLevel = 0.0f;
    v.stageProgress = 0.0f;
    v.lastGain = 0.0f;
}

void SamplerProcessor::pushHeldNote (int note) noexcept
{
    removeHeldNote (note);
    if (numHeldNotes == maxHeldNotes)
    {
        // Full: the oldest key drops off the bottom.
        std::move (heldNotes.begin() + 1, heldNotes.end(), heldNotes.begin());
        --numHeldNotes;
    }
    heldNotes[(size_t) numHeldNotes++] = note;
}

void SamplerProcessor::removeHeldNote (int note) noexcept
{
    int kept = 0;
    for (int i = 0; i < numHeldNotes; ++i)
        if (heldNotes[(size_t) i] != note)
            heldNotes[(size_t) kept++] = heldNotes[(size_t) i];
    numHeldNotes = kept;
}

void SamplerProcessor::releaseResources() {}

void SamplerProcessor::setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate)
{
    auto& slot = samples.writeBuffer();
    slot.buffer = std::move (buffer);
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    const int channels = juce::jmin (2, slot.buffer.getNumChannels());
    slot.numLevels = 1;
    const juce::AudioBuffer<float>* previous = &slot.buffer;
    while (channels > 0 && slot.numLevels < maxMipLevels && previous->getNumSamples() >= minMipSourceLength)
    {
        auto& level = slot.mips[(size_t) (slot.numLevels - 1)];
        decimateHalf (*previous, level, channels);
        previous = &level;
        ++slot.numLevels;
    }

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
        case voicesParamId:    voiceLimit.store (juce::jlimit (1, maxVoices, juce::roundToInt (value))); break;
        case voiceModeParamId: voiceMode.store (juce::jlimit (0, 2, juce::roundToInt (value))); break;
        case glideParamId:     glideMs.store (juce::jlimit (0.0f, maxGlideMs, value)); break;
        case glideModeParamId: glideMode.store (juce::jlimit (0, 1, juce::roundToInt (value))); break;
        case keyLowParamId:    keyLow.store (juce::jlimit (0, 127, juce::roundToInt (value))); break;
        case keyHighParamId:   keyHigh.store (juce::jlimit (0, 127, juce::roundToInt (value))); break;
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
    v.tailNoteOctaves = v.noteOctaves;
    v.tailNoteRatio = v.noteRatio;
    v.tailGain = v.lastGain;
    v.tailSamplesLeft = stealFadeSamples;
}

// Mono and Legato: one voice, last note priority.
// False when no voice is held.
bool SamplerProcessor::handleMonoNoteOn (int note, float velocityGain, double startSample)
{
    Voice* held = nullptr;
    for (auto& v : voices)
        if (v.active && v.phase != EnvelopePhase::Release && (held == nullptr || v.voiceOrder > held->voiceOrder))
            held = &v;

    if (held == nullptr)
        return false;

    pushHeldNote (note);
    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) == VoiceMode::Mono)
    {
        restartVoice (*held, startSample);
        held->velocityGain = velocityGain;
    }
    glideVoiceTo (*held, note, held->pitch);
    held->heldByPedal = false;
    held->voiceOrder = ++nextVoiceOrder;
    newestVoice = held;
    lastNoteOn = note;
    return true;
}

void SamplerProcessor::handleNoteOn (int note, float velocityGain, double startSample, bool oneShot, bool gate)
{
    const int lowKey = keyLow.load (std::memory_order_relaxed);
    const int highKey = keyHigh.load (std::memory_order_relaxed);
    if (note < juce::jmin (lowKey, highKey) || note > juce::jmax (lowKey, highKey))
        return;

    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) != VoiceMode::Poly)
    {
        if (handleMonoNoteOn (note, velocityGain, startSample))
            return;
        pushHeldNote (note);
    }

    // Glide from the newest voice, else last note.
    bool otherHeld = false;
    for (const auto& v : voices)
        if (v.active && v.phase != EnvelopePhase::Release && v.note != note) { otherHeld = true; break; }

    const bool glideOn = glideMs.load (std::memory_order_relaxed) > 0.0f && lastNoteOn >= 0
                         && (static_cast<GlideMode> (glideMode.load (std::memory_order_relaxed)) == GlideMode::Always || otherHeld);
    const double glideFrom = newestVoice != nullptr && newestVoice->active ? newestVoice->pitch : (double) lastNoteOn;

    // Same pitch retriggers in place, avoiding doubles.
    // Else free, then oldest releasing, then oldest.
    // Voices caps the slots a new note may take.
    const int limit = juce::jlimit (1, maxVoices, voiceLimit.load (std::memory_order_relaxed));
    Voice* target = nullptr;

    for (auto& v : voices)
        if (v.active && v.note == note) { target = &v; break; }

    if (target == nullptr)
        for (int i = 0; i < limit; ++i)
            if (! voices[(size_t) i].active) { target = &voices[(size_t) i]; break; }

    if (target == nullptr)
    {
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (int i = 0; i < limit; ++i)
        {
            auto& v = voices[(size_t) i];
            if (v.phase == EnvelopePhase::Release && v.voiceOrder < oldest) { oldest = v.voiceOrder; target = &v; }
        }
    }

    if (target == nullptr)
    {
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (int i = 0; i < limit; ++i)
            if (voices[(size_t) i].voiceOrder < oldest) { oldest = voices[(size_t) i].voiceOrder; target = &voices[(size_t) i]; }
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
    glideVoiceTo (*target, note, glideOn ? glideFrom : (double) note);
    newestVoice = target;
    lastNoteOn = note;
}

void SamplerProcessor::handleNoteOff (int note, double startSample)
{
    // Mono and Legato fall back to the newest held key.
    if (const auto mode = static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)); mode != VoiceMode::Poly)
    {
        removeHeldNote (note);
        if (numHeldNotes > 0)
        {
            for (auto& v : voices)
                if (v.active && v.note == note && v.phase != EnvelopePhase::Release)
                {
                    if (mode == VoiceMode::Mono)
                        restartVoice (v, startSample);
                    glideVoiceTo (v, heldNotes[(size_t) (numHeldNotes - 1)], v.pitch);
                    v.heldByPedal = false;
                }
            return;
        }
    }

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
                setVoicePitch (v, v.pitch);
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

    // Sustain loop in whole samples, at least one long.
    // Whole samples keep the wrap period exact at level 0.
    const double loopStartSample = sampleLength > 0
                                       ? std::round (juce::jlimit (playStartSample, endSample - 1.0,
                                                                   (double) loopStartFraction.load (std::memory_order_relaxed) * sampleLength))
                                       : 0.0;
    const double loopEndSample = sampleLength > 0
                                     ? juce::jmax (loopStartSample + 1.0,
                                                   std::round (juce::jlimit (loopStartSample + 1.0, endSample,
                                                                             (double) loopEndFraction.load (std::memory_order_relaxed) * sampleLength)))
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
                                  ? std::floor (juce::jmin ((double) loopFadeMs.load (std::memory_order_relaxed) / 1000.0
                                                                * slot.sourceSampleRate,
                                                            loopSpan * 0.5))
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

    const int lastIndex = sampleLength - 1;
    const bool monoSource = sampleChannels == 1;

    // Level 0 is the source; mono leaves r null.
    struct LevelView { const float* l = nullptr; const float* r = nullptr; int last = 0; };
    std::array<LevelView, maxMipLevels> levels {};
    const int numLevels = sampleLength > 0 ? juce::jlimit (1, maxMipLevels, slot.numLevels) : 1;
    for (int k = 0; sampleLength > 0 && k < numLevels; ++k)
    {
        const auto& b = k == 0 ? slot.buffer : slot.mips[(size_t) (k - 1)];
        levels[(size_t) k] = { b.getReadPointer (0), monoSource ? nullptr : b.getReadPointer (1), b.getNumSamples() - 1 };
    }

    // Source samples per output sample at 0 semitones.
    const double sourceOctaves = std::log2 (slot.sourceSampleRate / currentSampleRate);

    // Hermite read in physical coordinates of one level.
    // Reverse mirrors the position first.
    // `wraps` sends points past Loop End to the wrap.
    const auto readRaw = [&] (int level, double position, bool wraps, float& outL, float& outR)
    {
        const auto& lv = levels[(size_t) level];
        const double forward = juce::jlimit (0.0, (double) lastIndex, reverse ? (double) lastIndex - position : position);
        const double phys = std::ldexp (forward, -level);
        const int p0 = juce::jlimit (0, lv.last, (int) phys);
        const float frac = juce::jlimit (0.0f, 1.0f, (float) (phys - (double) p0));

        const auto plainAt = [&lv] (const float* d, int j) { return d[juce::jlimit (0, lv.last, j)]; };
        const auto interpolateAt = [&] (const float* d, double x)
        {
            const int i0 = juce::jlimit (0, lv.last, (int) std::floor (x));
            const float f = juce::jlimit (0.0f, 1.0f, (float) (x - (double) i0));
            return hermite (plainAt (d, i0 - 1), plainAt (d, i0), plainAt (d, i0 + 1), plainAt (d, i0 + 2), f);
        };

        // Wrapped taps fall off this level's grid: interpolate.
        std::array<float, 4> tapL {}, tapR {};
        for (int k = 0; k < 4; ++k)
        {
            const int j = p0 - 1 + k;
            const double s = std::ldexp ((double) j, level);
            const double virt = reverse ? (double) lastIndex - s : s;
            if (wraps && virt >= loopEndSample)
            {
                const double wrapped = wrapIntoLoop (virt);
                const double x = std::ldexp (reverse ? (double) lastIndex - wrapped : wrapped, -level);
                tapL[(size_t) k] = interpolateAt (lv.l, x);
                tapR[(size_t) k] = lv.r != nullptr ? interpolateAt (lv.r, x) : tapL[(size_t) k];
            }
            else
            {
                tapL[(size_t) k] = plainAt (lv.l, j);
                tapR[(size_t) k] = lv.r != nullptr ? plainAt (lv.r, j) : tapL[(size_t) k];
            }
        }

        outL = hermite (tapL[0], tapL[1], tapL[2], tapL[3], frac);
        outR = lv.r != nullptr ? hermite (tapR[0], tapR[1], tapR[2], tapR[3], frac) : outL;
    };

    // readRaw plus the loop crossfade.
    const auto readFrame = [&] (int level, double position, bool wraps, float& outL, float& outR)
    {
        readRaw (level, position, wraps, outL, outR);

        if (! (wraps && crossfading && position >= fadeStart))
            return;

        const float w = juce::jlimit (0.0f, 1.0f, (float) ((position - fadeStart) / fadeLength));
        const float fadeOutGain = std::cos (w * juce::MathConstants<float>::halfPi);
        const float fadeInGain = std::sin (w * juce::MathConstants<float>::halfPi);

        float inL = 0.0f, inR = 0.0f;
        readRaw (level, position - crossfadeOffset, false, inL, inR);
        outL = outL * fadeOutGain + inL * fadeInGain;
        outR = outR * fadeOutGain + inR * fadeInGain;
    };

    // `octaves` is log2 of the step in source samples.
    // Blends the two levels around it.
    const auto readVoice = [&] (double position, bool wraps, double octaves, float& outL, float& outR)
    {
        if (octaves <= 0.0 || numLevels == 1)
        {
            readFrame (0, position, wraps, outL, outR);
            return;
        }

        const int lo = (int) octaves;
        if (lo >= numLevels - 1)
        {
            readFrame (numLevels - 1, position, wraps, outL, outR);
            return;
        }

        float hiL = 0.0f, hiR = 0.0f;
        readFrame (lo, position, wraps, outL, outR);
        readFrame (lo + 1, position, wraps, hiL, hiR);
        const float w = (float) (octaves - (double) lo);
        outL += (hiL - outL) * w;
        outR += (hiR - outR) * w;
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
                handleNoteOff (msg.getNoteNumber(), playStartSample);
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
                numHeldNotes = 0;
                for (auto& v : voices)
                    if (v.active && v.phase != EnvelopePhase::Release)
                        startRelease (v);
            }
            else if (msg.isAllSoundOff())
            {
                numHeldNotes = 0;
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

        // Stereo: PanProcessor's linear balance.
        // Mono: constant power, unity at centre.
        if (monoSource && p != lastMonoPan)
        {
            const float theta = (p + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
            monoPanLeft = juce::MathConstants<float>::sqrt2 * std::cos (theta);
            monoPanRight = juce::MathConstants<float>::sqrt2 * std::sin (theta);
            lastMonoPan = p;
        }
        const auto leftGain = g * (monoSource ? monoPanLeft : 1.0f - juce::jmax (0.0f, p));
        const auto rightGain = g * (monoSource ? monoPanRight : 1.0f + juce::jmin (0.0f, p));
        if (t != lastTuneSemitones)
        {
            lastTuneSemitones = t;
            tuneRatio = std::exp2 ((double) t / 12.0);
        }
        const double rateRatio = tuneRatio * (slot.sourceSampleRate / currentSampleRate);
        const double rateOctaves = (double) t / 12.0 + sourceOctaves;

        float mixL = 0.0f;
        float mixR = 0.0f;

        for (auto& v : voices)
        {
            // One-Shot never loops.
            const bool voiceLoops = loop && ! v.oneShot;
            const double voiceEnd = voiceLoops ? loopEndSample : endSample;

            // Knob drags may strand voices past the window.
            // Before the tail, so the tail sounds this sample.
            if (v.active && v.position >= voiceEnd)
            {
                if (voiceLoops)
                {
                    v.position = wrapIntoLoop (v.position);
                }
                else
                {
                    startTail (v);
                    v.active = false;
                }
            }

            if (v.tailActive)
            {
                const bool tailLoops = loop && ! v.tailOneShot;
                float sL = 0.0f, sR = 0.0f;
                readVoice (v.tailPosition, tailLoops, rateOctaves + v.tailNoteOctaves, sL, sR);
                const float tailGain = v.tailGain * (float) v.tailSamplesLeft / (float) stealFadeSamples;
                mixL += sL * tailGain;
                mixR += sR * tailGain;

                // Past End too, so a dragged End fades, not cuts.
                v.tailPosition += rateRatio * v.tailNoteRatio;
                if (v.tailPosition >= (tailLoops ? loopEndSample : (double) sampleLength))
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

            if (v.glideSamplesLeft > 0)
                setVoicePitch (v, --v.glideSamplesLeft == 0 ? (double) v.note : v.pitch + v.glideStep);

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
            readVoice (v.position, voiceLoops, rateOctaves + v.noteOctaves, sL, sR);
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
