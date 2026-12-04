#include "GranularProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // SamplerProcessor.cpp's exponentialFall: the Decay/Release curve, and
    // the Perc window's tail. fallFloor is std::exp (-fallCurvature).
    constexpr float fallCurvature = 3.0f;
    constexpr float fallFloor = 0.049787068f;

    inline float exponentialFall (float x) noexcept
    {
        return (std::exp (-fallCurvature * x) - fallFloor) / (1.0f - fallFloor);
    }

    // Perc window: a linear rise over this much of the grain, then the fall.
    constexpr float percAttack = 0.04f;
    // Tukey window: the cosine taper at each end, as a fraction of the grain.
    constexpr float tukeyTaper = 0.25f;
}

GranularProcessor::GranularProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("In", juce::AudioChannelSet::stereo())
                          .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    const auto pi = juce::MathConstants<float>::pi;
    for (int k = 0; k <= windowTableSize; ++k)
    {
        const float x = (float) k / (float) windowTableSize;
        windowTables[(size_t) Window::Hann][(size_t) k] = 0.5f - 0.5f * std::cos (2.0f * pi * x);
        windowTables[(size_t) Window::Triangle][(size_t) k] = 1.0f - std::abs (2.0f * x - 1.0f);

        const float edge = juce::jmin (x, 1.0f - x);
        windowTables[(size_t) Window::Tukey][(size_t) k] =
            edge >= tukeyTaper ? 1.0f : 0.5f - 0.5f * std::cos (pi * edge / tukeyTaper);

        windowTables[(size_t) Window::Perc][(size_t) k] =
            x < percAttack ? x / percAttack : exponentialFall ((x - percAttack) / (1.0f - percAttack));
    }

    for (auto& p : livePeaks)
        p.store (0.0f, std::memory_order_relaxed);
    for (auto& p : displayPositions)
        p.store (0.0f, std::memory_order_relaxed);
    for (auto& l : displayLevels)
        l.store (0.0f, std::memory_order_relaxed);
}

void GranularProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    for (auto* p : { &gain, &position, &sprayMs, &grainSizeMs, &density, &pitch, &pitchSpread, &panSpread, &reverse })
        p->prepare (currentSampleRate, samplesPerBlock);

    for (auto& v : voices)
        v = Voice {};
    for (auto& g : grains)
        g = Grain {};

    sustainPedalDown = false;
    stealFadeSamples = juce::jmax (1, juce::roundToInt (stealFadeSeconds * currentSampleRate));

    liveRingLength = juce::jmax (1024, (int) std::ceil (liveBufferSeconds * currentSampleRate));
    liveRing.setSize (2, liveRingLength);
    liveRing.clear();
    liveWritten = 0;
    livePeakBucketSize = juce::jmax (1, liveRingLength / livePeakBuckets);
    livePeakFill = 0;
    livePeakRunning = 0.0f;
    livePeakHeadAudio = 0;
    for (auto& p : livePeaks)
        p.store (0.0f, std::memory_order_relaxed);
    livePeakHead.store (0, std::memory_order_relaxed);
    displayCount.store (0, std::memory_order_relaxed);
}

void GranularProcessor::releaseResources() {}

void GranularProcessor::setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate)
{
    auto& slot = samples.writeBuffer();
    slot.buffer = std::move (buffer);
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    samples.publish();
}

void GranularProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case gainParamId:        gain.setTargetDecibels (value, gainRange); break;
        case sourceParamId:      source.store (juce::jlimit (0, numSources - 1, juce::roundToInt (value))); break;
        case positionParamId:    position.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case sprayParamId:       sprayMs.setTargetValue (juce::jlimit (minSprayMs, maxSprayMs, value)); break;
        case grainSizeParamId:   grainSizeMs.setTargetValue (juce::jlimit (minGrainSizeMs, maxGrainSizeMs, value)); break;
        case densityParamId:     density.setTargetValue (juce::jlimit (minDensity, maxDensity, value)); break;
        case pitchParamId:       pitch.setTargetValue (juce::jlimit (-maxPitch, maxPitch, value)); break;
        case pitchSpreadParamId: pitchSpread.setTargetValue (juce::jlimit (0.0f, maxPitchSpread, value)); break;
        case panSpreadParamId:   panSpread.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case reverseParamId:     reverse.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case windowParamId:      window.store (juce::jlimit (0, numWindows - 1, juce::roundToInt (value))); break;
        case attackParamId:      attackMs.store (juce::jlimit (0.0f, maxEnvelopeMs, value)); break;
        case decayParamId:       decayMs.store (juce::jlimit (0.0f, maxEnvelopeMs, value)); break;
        case sustainParamId:     sustainLevel.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case releaseParamId:     releaseMs.store (juce::jlimit (0.0f, maxReleaseMs, value)); break;
        case droneParamId:       droneEnabled.store (value >= 0.5f); break;
        default: break;
    }
}

void GranularProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    switch (paramId)
    {
        case gainParamId:        gain.pushRampDecibels (values, numSamples, gainRange); break;
        case positionParamId:    position.pushRamp (values, numSamples); break;
        case sprayParamId:       sprayMs.pushRamp (values, numSamples); break;
        case grainSizeParamId:   grainSizeMs.pushRamp (values, numSamples); break;
        case densityParamId:     density.pushRamp (values, numSamples); break;
        case pitchParamId:       pitch.pushRamp (values, numSamples); break;
        case pitchSpreadParamId: pitchSpread.pushRamp (values, numSamples); break;
        case panSpreadParamId:   panSpread.pushRamp (values, numSamples); break;
        case reverseParamId:     reverse.pushRamp (values, numSamples); break;
        default:                 ParameterizedNode::setParamValueRamp (paramId, values, numSamples); break;
    }
}

void GranularProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case gainParamId:        gain.setModulationMode (mode); break;
        case positionParamId:    position.setModulationMode (mode); break;
        case sprayParamId:       sprayMs.setModulationMode (mode); break;
        case grainSizeParamId:   grainSizeMs.setModulationMode (mode); break;
        case densityParamId:     density.setModulationMode (mode); break;
        case pitchParamId:       pitch.setModulationMode (mode); break;
        case pitchSpreadParamId: pitchSpread.setModulationMode (mode); break;
        case panSpreadParamId:   panSpread.setModulationMode (mode); break;
        case reverseParamId:     reverse.setModulationMode (mode); break;
        default: break;
    }
}

float GranularProcessor::windowAt (int shape, float x) const noexcept
{
    const auto& table = windowTables[(size_t) juce::jlimit (0, numWindows - 1, shape)];
    const float scaled = juce::jlimit (0.0f, 1.0f, x) * (float) windowTableSize;
    const int i0 = juce::jmin (windowTableSize - 1, (int) scaled);
    const float frac = scaled - (float) i0;
    return table[(size_t) i0] + frac * (table[(size_t) i0 + 1] - table[(size_t) i0]);
}

void GranularProcessor::readSample (const Grain& g, const SampleSlot& slot, float& outL, float& outR) const noexcept
{
    outL = outR = 0.0f;

    if (g.live)
    {
        if (liveRingLength <= 0)
            return;

        const double floorPos = std::floor (g.position);
        const auto base = (int64_t) floorPos;
        const float frac = (float) (g.position - floorPos);
        const auto wrap = [this] (int64_t t) { return (int) (((t % liveRingLength) + liveRingLength) % liveRingLength); };
        const int i0 = wrap (base);
        const int i1 = wrap (base + 1);
        const float* l = liveRing.getReadPointer (0);
        const float* r = liveRing.getReadPointer (1);
        outL = l[i0] + frac * (l[i1] - l[i0]);
        outR = r[i0] + frac * (r[i1] - r[i0]);
        return;
    }

    const int length = slot.buffer.getNumSamples();
    if (length == 0 || g.position < 0.0 || g.position > (double) (length - 1))
        return;

    const int p0 = (int) g.position;
    const int p1 = juce::jmin (p0 + 1, length - 1);
    const float frac = (float) (g.position - (double) p0);
    const int chR = juce::jmin (1, slot.buffer.getNumChannels() - 1);
    const float l0 = slot.buffer.getSample (0, p0), l1 = slot.buffer.getSample (0, p1);
    const float r0 = slot.buffer.getSample (chR, p0), r1 = slot.buffer.getSample (chR, p1);
    outL = l0 + frac * (l1 - l0);
    outR = r0 + frac * (r1 - r0);
}

void GranularProcessor::writeLiveInput (float left, float right) noexcept
{
    if (liveRingLength <= 0)
        return;

    const int index = (int) (liveWritten % liveRingLength);
    liveRing.setSample (0, index, left);
    liveRing.setSample (1, index, right);
    ++liveWritten;

    livePeakRunning = juce::jmax (livePeakRunning, std::abs (left), std::abs (right));
    if (++livePeakFill >= livePeakBucketSize)
    {
        livePeaks[(size_t) livePeakHeadAudio].store (juce::jmin (1.0f, livePeakRunning), std::memory_order_relaxed);
        livePeakHeadAudio = (livePeakHeadAudio + 1) % livePeakBuckets;
        livePeakHead.store (livePeakHeadAudio, std::memory_order_relaxed);
        livePeakFill = 0;
        livePeakRunning = 0.0f;
    }
}

void GranularProcessor::startRelease (Voice& v)
{
    v.phase = EnvelopePhase::Release;
    v.stageProgress = 0.0f;
    v.releaseStartLevel = v.envelopeLevel;
    v.heldByPedal = false;
}

void GranularProcessor::detachGrainsOf (int voiceIndex)
{
    const float level = voices[(size_t) voiceIndex].envelopeLevel;
    for (auto& g : grains)
    {
        if (! g.active || g.voice != voiceIndex)
            continue;

        g.voice = -1;
        g.detachedLevel = level;
        g.detachedLeft = stealFadeSamples;
    }
}

void GranularProcessor::killGrainsOf (int voiceIndex)
{
    for (auto& g : grains)
        if (g.active && g.voice == voiceIndex)
            g.active = false;
}

void GranularProcessor::startVoice (int index, int note, float velocity, bool keepLevel)
{
    auto& v = voices[(size_t) index];

    if (! keepLevel)
    {
        detachGrainsOf (index);
        v.envelopeLevel = 0.0f;
    }

    // Attack is linear, so starting its progress at the current level picks
    // the ramp up from there instead of from silence.
    v.active = true;
    v.note = note;
    v.velocity = velocity;
    v.phase = EnvelopePhase::Attack;
    v.stageProgress = keepLevel ? juce::jlimit (0.0f, 1.0f, v.envelopeLevel) : 0.0f;
    v.releaseStartLevel = 0.0f;
    v.heldByPedal = false;
    v.voiceOrder = ++nextVoiceOrder;
    // The first grain starts at once, so a note speaks on its own sample.
    if (! keepLevel)
        v.spawnPhase = 1.0;
}

void GranularProcessor::handleNoteOn (int note, float velocity)
{
    // Same choice order as SamplerProcessor::handleNoteOn: the same note
    // retriggers in place, then a free voice, then the oldest releasing
    // voice, then the oldest overall. The Drone voice is never a candidate.
    int target = -1;

    for (int i = 0; i < numVoices; ++i)
        if (voices[(size_t) i].active && voices[(size_t) i].note == note) { target = i; break; }

    if (target >= 0)
    {
        startVoice (target, note, velocity, true);
        return;
    }

    for (int i = 0; i < numVoices && target < 0; ++i)
        if (! voices[(size_t) i].active)
            target = i;

    const auto oldestWhere = [this] (bool releasingOnly)
    {
        int found = -1;
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (int i = 0; i < numVoices; ++i)
        {
            const auto& v = voices[(size_t) i];
            if ((! releasingOnly || v.phase == EnvelopePhase::Release) && v.voiceOrder < oldest)
            {
                oldest = v.voiceOrder;
                found = i;
            }
        }
        return found;
    };

    if (target < 0) target = oldestWhere (true);
    if (target < 0) target = oldestWhere (false);
    if (target < 0)
        return;

    startVoice (target, note, velocity, false);
}

void GranularProcessor::handleNoteOff (int note)
{
    for (int i = 0; i < numVoices; ++i)
    {
        auto& v = voices[(size_t) i];
        if (! v.active || v.note != note || v.phase == EnvelopePhase::Release)
            continue;

        if (sustainPedalDown)
            v.heldByPedal = true;
        else
            startRelease (v);
    }
}

void GranularProcessor::handleSustainPedal (bool down)
{
    sustainPedalDown = down;

    if (! down)
        for (int i = 0; i < numVoices; ++i)
            if (voices[(size_t) i].active && voices[(size_t) i].heldByPedal)
                startRelease (voices[(size_t) i]);
}

void GranularProcessor::spawnGrain (int voiceIndex, const SpawnParams& p, const SampleSlot& slot)
{
    Grain* g = nullptr;
    for (auto& candidate : grains)
        if (! candidate.active) { g = &candidate; break; }

    // A full pool drops the new grain: the sound is already as dense as it
    // can get, and stealing a sounding grain would click.
    if (g == nullptr)
        return;

    const auto bipolar = [this] { return random.nextFloat() * 2.0f - 1.0f; };
    const auto& voice = voices[(size_t) voiceIndex];
    const double sr = currentSampleRate;

    const float semitones = (float) (voice.note - rootNote) + p.pitch + bipolar() * p.pitchSpread;
    const double pitchRatio = std::pow (2.0, (double) semitones / 12.0);
    const bool reversed = random.nextFloat() < p.reverse;
    int length = juce::jmax (1, (int) std::lround ((double) p.grainSizeMs * sr / 1000.0));

    double start = 0.0;
    double ratio = pitchRatio;

    if (p.live)
    {
        if (liveRingLength <= 0)
            return;

        const double ringLength = (double) liveRingLength;
        // A grain too long to fit between the write head and the far end is
        // shortened - see this class's DESIGN NOTE, live reads.
        if ((double) length * (ratio + 1.0) + 8.0 > ringLength)
            length = juce::jmax (1, (int) ((ringLength - 8.0) / (ratio + 1.0)));

        const double span = (double) length * ratio;
        const double minDelay = span + 2.0;
        const double maxDelay = juce::jmax (minDelay, ringLength - (double) length - 4.0);
        const double delay = juce::jlimit (minDelay, maxDelay,
                                           (double) p.position * ringLength + (double) bipolar() * p.sprayMs * sr / 1000.0);
        const double windowStart = (double) (liveWritten - 1) - delay;
        start = reversed ? windowStart + span : windowStart;
    }
    else
    {
        const int sampleLength = slot.buffer.getNumSamples();
        if (sampleLength == 0)
            return;

        const double sourceRate = slot.sourceSampleRate;
        ratio = pitchRatio * sourceRate / sr;
        const double span = (double) length * ratio;
        const double centre = (double) p.position * (double) sampleLength
                              + (double) bipolar() * p.sprayMs * sourceRate / 1000.0;
        const double windowStart = juce::jlimit (0.0, juce::jmax (0.0, (double) (sampleLength - 1) - span), centre);
        start = reversed ? juce::jmin ((double) (sampleLength - 1), windowStart + span) : windowStart;
    }

    // Balance pan, the PanProcessor/SamplerProcessor formula.
    const float pan = bipolar() * p.panSpread;

    g->active = true;
    g->live = p.live;
    g->voice = voiceIndex;
    g->position = start;
    g->increment = reversed ? -ratio : ratio;
    g->length = length;
    g->age = 0;
    g->window = p.window;
    g->amplitude = voice.velocity / std::sqrt (juce::jmax (1.0f, p.density * p.grainSizeMs / 1000.0f));
    g->leftGain = 1.0f - juce::jmax (0.0f, pan);
    g->rightGain = 1.0f + juce::jmin (0.0f, pan);
    g->detachedLevel = 0.0f;
    g->detachedLeft = 0;
    g->lastLevel = 0.0f;
}

void GranularProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    const int inChannels = getTotalNumInputChannels();
    const int outChannels = buffer.getNumChannels();

    if (samples.acquireLatest())
    {
        // A new file can be shorter than the one sample grains measured
        // their positions against. A load is rare: silence them.
        for (auto& g : grains)
            if (! g.live)
                g.active = false;
    }
    const auto& slot = samples.readBuffer();

    const bool live = source.load (std::memory_order_relaxed) == (int) Source::Live;
    const int windowShape = window.load (std::memory_order_relaxed);

    // Drone voice, see this class's doc comment.
    auto& drone = voices[(size_t) droneVoice];
    if (droneEnabled.load (std::memory_order_relaxed))
    {
        if (! drone.active || drone.phase == EnvelopePhase::Release)
            startVoice (droneVoice, rootNote, 1.0f, drone.active);
    }
    else if (drone.active && drone.phase != EnvelopePhase::Release)
    {
        startRelease (drone);
    }

    const double sr = currentSampleRate;
    const auto incFor = [sr] (double seconds) { return seconds > 0.0 ? (float) (1.0 / (seconds * sr)) : 1.0f; };
    const float attackInc = incFor (attackMs.load (std::memory_order_relaxed) / 1000.0);
    const float decayInc = incFor (decayMs.load (std::memory_order_relaxed) / 1000.0);
    const float sustain = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const float releaseInc = incFor (juce::jmax ((double) releaseMs.load (std::memory_order_relaxed) / 1000.0, minReleaseSeconds));

    for (auto* p : { &gain, &position, &sprayMs, &grainSizeMs, &density, &pitch, &pitchSpread, &panSpread, &reverse })
        p->beginBlock();

    const float* inL = inChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* inR = inChannels > 1 ? buffer.getReadPointer (1) : inL;
    float* outL = outChannels > 0 ? buffer.getWritePointer (0) : nullptr;
    float* outR = outChannels > 1 ? buffer.getWritePointer (1) : nullptr;

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate MIDI, SamplerProcessor::processBlock's reasoning.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
                handleNoteOn (msg.getNoteNumber(), msg.getFloatVelocity());
            else if (msg.isNoteOff())
                handleNoteOff (msg.getNoteNumber());
            else if (msg.isSustainPedalOn())
                handleSustainPedal (true);
            else if (msg.isSustainPedalOff() || msg.isResetAllControllers())
                handleSustainPedal (false);
            else if (msg.isAllNotesOff())
            {
                for (int v = 0; v < numVoices; ++v)
                    if (voices[(size_t) v].active && voices[(size_t) v].phase != EnvelopePhase::Release)
                        startRelease (voices[(size_t) v]);
            }
            else if (msg.isAllSoundOff())
            {
                for (int v = 0; v < numVoices; ++v)
                {
                    detachGrainsOf (v);
                    voices[(size_t) v].active = false;
                }
            }
            ++midiIt;
        }

        // In place: read this sample's input before the output overwrites it.
        const float liveL = inL != nullptr ? inL[i] : 0.0f;
        const float liveR = inR != nullptr ? inR[i] : 0.0f;
        writeLiveInput (liveL, liveR);

        const float g = gain.getNextValue();
        const SpawnParams params { position.getNextValue(), sprayMs.getNextValue(), grainSizeMs.getNextValue(),
                                   density.getNextValue(), pitch.getNextValue(), pitchSpread.getNextValue(),
                                   panSpread.getNextValue(), reverse.getNextValue(), live, windowShape };

        for (int vi = 0; vi <= numVoices; ++vi)
        {
            auto& v = voices[(size_t) vi];
            if (! v.active)
                continue;

            if (v.phase == EnvelopePhase::Attack)
            {
                v.stageProgress += attackInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.envelopeLevel = 1.0f;
                    v.stageProgress = 0.0f;
                    v.phase = EnvelopePhase::Decay;
                }
                else
                {
                    v.envelopeLevel = v.stageProgress;
                }
            }
            else if (v.phase == EnvelopePhase::Decay)
            {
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
                v.envelopeLevel = sustain;
            }
            else
            {
                v.stageProgress += releaseInc;
                if (v.stageProgress >= 1.0f)
                {
                    v.active = false;
                    v.envelopeLevel = 0.0f;
                    killGrainsOf (vi);
                    continue;
                }
                v.envelopeLevel = v.releaseStartLevel * exponentialFall (v.stageProgress);
            }

            v.spawnPhase += (double) params.density / sr;
            if (v.spawnPhase >= 1.0)
            {
                v.spawnPhase -= std::floor (v.spawnPhase);
                spawnGrain (vi, params, slot);
            }
        }

        float mixL = 0.0f, mixR = 0.0f;

        for (auto& grain : grains)
        {
            if (! grain.active)
                continue;

            float envelope = 0.0f;
            if (grain.voice >= 0)
            {
                envelope = voices[(size_t) grain.voice].envelopeLevel;
            }
            else
            {
                envelope = grain.detachedLevel * (float) grain.detachedLeft / (float) stealFadeSamples;
                if (--grain.detachedLeft <= 0)
                    grain.active = false;
            }

            const float level = windowAt (grain.window, (float) grain.age / (float) grain.length) * envelope;
            grain.lastLevel = level;

            float sL = 0.0f, sR = 0.0f;
            readSample (grain, slot, sL, sR);
            const float amp = level * grain.amplitude;
            mixL += sL * amp * grain.leftGain;
            mixR += sR * amp * grain.rightGain;

            grain.position += grain.increment;
            if (++grain.age >= grain.length)
                grain.active = false;
        }

        if (outL != nullptr) outL[i] = mixL * g;
        if (outR != nullptr) outR[i] = mixR * g;
    }

    for (int ch = 2; ch < outChannels; ++ch)
        buffer.clear (ch, 0, numSamples);

    publishDisplay();
}

void GranularProcessor::publishDisplay() noexcept
{
    const auto& slot = samples.readBuffer();   // audio thread, after processBlock's claim
    const int sampleLength = slot.buffer.getNumSamples();
    const bool live = source.load (std::memory_order_relaxed) == (int) Source::Live;

    int count = 0;
    for (const auto& g : grains)
    {
        if (count >= maxDisplayGrains)
            break;
        if (! g.active || g.live != live)
            continue;

        float fraction = 0.0f;
        if (g.live)
            fraction = liveRingLength > 0 ? (float) (((double) liveWritten - g.position) / (double) liveRingLength) : 0.0f;
        else
            fraction = sampleLength > 0 ? (float) (g.position / (double) sampleLength) : 0.0f;

        displayPositions[(size_t) count].store (juce::jlimit (0.0f, 1.0f, fraction), std::memory_order_relaxed);
        displayLevels[(size_t) count].store (juce::jlimit (0.0f, 1.0f, g.lastLevel), std::memory_order_relaxed);
        ++count;
    }

    displayCount.store (count, std::memory_order_relaxed);
    displayLive.store (live, std::memory_order_relaxed);
}

GranularProcessor::DisplayState GranularProcessor::getDisplayState() const noexcept
{
    DisplayState state;
    state.count = juce::jlimit (0, maxDisplayGrains, displayCount.load (std::memory_order_relaxed));
    state.live = displayLive.load (std::memory_order_relaxed);
    for (int i = 0; i < state.count; ++i)
        state.grains[(size_t) i] = { displayPositions[(size_t) i].load (std::memory_order_relaxed),
                                     displayLevels[(size_t) i].load (std::memory_order_relaxed) };
    return state;
}

void GranularProcessor::getLivePeaks (std::array<float, (size_t) livePeakBuckets>& out) const noexcept
{
    const int head = livePeakHead.load (std::memory_order_relaxed);
    for (int k = 0; k < livePeakBuckets; ++k)
        out[(size_t) k] = livePeaks[(size_t) ((head - 1 - k + 2 * livePeakBuckets) % livePeakBuckets)].load (std::memory_order_relaxed);
}

} // namespace loom
