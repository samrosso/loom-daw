#include "DrumKitProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // SamplerProcessor.cpp's Decay/Release shape, copied rather than shared:
    // that one sits in an anonymous namespace, and the two must stay
    // numerically identical only by intent, not by contract.
    constexpr float fallCurvature = 3.0f;
    constexpr float fallFloor = 0.049787068f;   // std::exp (-fallCurvature)

    inline float exponentialFall (float x) noexcept
    {
        return (std::exp (-fallCurvature * x) - fallFloor) / (1.0f - fallFloor);
    }
}

DrumKitProcessor::DrumKitProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::discreteChannels (numOutputChannels)))
{
}

void DrumKitProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    for (auto& p : pads)
    {
        p.gain.prepare (currentSampleRate, samplesPerBlock);
        p.pan.prepare (currentSampleRate, samplesPerBlock);
        p.tune.prepare (currentSampleRate, samplesPerBlock);
        p.lastTune = p.tune.getTargetValue();
        p.tuneRatio = std::pow (2.0, (double) p.lastTune / 12.0);
        p.playbackFraction.store (-1.0f, std::memory_order_relaxed);
    }

    for (auto& v : voices)
        v = Voice {};

    stealFadeSamples = juce::jmax (1, juce::roundToInt (stealFadeSeconds * currentSampleRate));
    chokeFadeSamples = juce::jmax (1, juce::roundToInt (chokeFadeSeconds * currentSampleRate));
    declickSamples = juce::jmax (1.0, endDeclickSeconds * currentSampleRate);
}

void DrumKitProcessor::releaseResources() {}

void DrumKitProcessor::setPadSample (int pad, std::shared_ptr<const juce::AudioBuffer<float>> buffer, double sourceSampleRate)
{
    if (pad < 0 || pad >= numPads)
        return;

    auto& p = pads[(size_t) pad];
    auto& slot = p.samples.writeBuffer();
    slot.buffer = (buffer != nullptr && buffer->getNumSamples() > 0) ? std::move (buffer) : nullptr;
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    p.samples.publish();
}

void DrumKitProcessor::pushAudition (int pad, float velocity, bool noteOn)
{
    if (pad < 0 || pad >= numPads)
        return;

    const auto scope = auditionFifo.write (1);
    if (scope.blockSize1 > 0)
        auditionRing[(size_t) scope.startIndex1] = { pad, juce::jlimit (0.0f, 1.0f, velocity), noteOn };
    else
        juce::Logger::writeToLog ("DrumKitProcessor: audition queue full, dropping a pad hit");
}

void DrumKitProcessor::setParamValue (uint32_t id, float value)
{
    const auto decoded = decodeParamId (id);
    if (! decoded.has_value())
        return;

    auto& p = pads[(size_t) decoded->pad];
    switch (decoded->local)
    {
        case gainLocal:     p.gain.setTargetDecibels (value, gainRange); break;
        case panLocal:      p.pan.setTargetValue (juce::jlimit (-1.0f, 1.0f, value)); break;
        case tuneLocal:     p.tune.setTargetValue (juce::jlimit (-maxTuneSemitones, maxTuneSemitones, value)); break;
        case startLocal:    p.startFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case endLocal:      p.endFraction.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case attackLocal:   p.attackMs.store (juce::jlimit (0.0f, maxAttackMs, value)); break;
        case decayLocal:    p.decayMs.store (juce::jlimit (minDecayMs, decayOffMs, value)); break;
        case releaseLocal:  p.releaseMs.store (juce::jlimit (minReleaseMs, maxReleaseMs, value)); break;
        case velocityLocal: p.velocityAmount.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case modeLocal:     p.mode.store (value >= 0.5f ? 1 : 0); break;
        case chokeLocal:    p.choke.store (juce::jlimit (0, numChokeGroups, (int) std::lround (value))); break;
        case outputLocal:   p.output.store (value >= 0.5f ? 1 : 0); break;
        case reverseLocal:  break;   // resolved by ProjectController, see the class comment
        default: break;
    }
}

void DrumKitProcessor::setParamValueRamp (uint32_t id, const float* values, int numSamples)
{
    if (const auto decoded = decodeParamId (id))
    {
        auto& p = pads[(size_t) decoded->pad];
        switch (decoded->local)
        {
            case gainLocal: p.gain.pushRampDecibels (values, numSamples, gainRange); return;
            case panLocal:  p.pan.pushRamp (values, numSamples); return;
            case tuneLocal: p.tune.pushRamp (values, numSamples); return;
            default: break;
        }
    }

    ParameterizedNode::setParamValueRamp (id, values, numSamples);
}

void DrumKitProcessor::setParamModulated (uint32_t id, int mode)
{
    const auto decoded = decodeParamId (id);
    if (! decoded.has_value())
        return;

    auto& p = pads[(size_t) decoded->pad];
    switch (decoded->local)
    {
        case gainLocal: p.gain.setModulationMode (mode); break;
        case panLocal:  p.pan.setModulationMode (mode); break;
        case tuneLocal: p.tune.setModulationMode (mode); break;
        default: break;
    }
}

uint32_t DrumKitProcessor::getPadTriggerCount (int pad) const noexcept
{
    return pad >= 0 && pad < numPads ? pads[(size_t) pad].triggerCount.load (std::memory_order_relaxed) : 0;
}

float DrumKitProcessor::getPadLastVelocity (int pad) const noexcept
{
    return pad >= 0 && pad < numPads ? pads[(size_t) pad].lastVelocity.load (std::memory_order_relaxed) : 0.0f;
}

float DrumKitProcessor::getPadPlaybackFraction (int pad) const noexcept
{
    return pad >= 0 && pad < numPads ? pads[(size_t) pad].playbackFraction.load (std::memory_order_relaxed) : -1.0f;
}

int DrumKitProcessor::getActiveVoiceCount() const noexcept
{
    int count = 0;
    for (const auto& v : voices)
        if (v.active)
            ++count;
    return count;
}

void DrumKitProcessor::startFade (Voice& v, int samples)
{
    if (! v.active)
        return;

    // Already fading at least as fast: leave it.
    if (v.fadeTotal > 0 && v.fadeLeft <= samples)
        return;

    // A slower fade in flight: fold where it got to into the voice's gain,
    // so the new, faster fade starts from the level heard right now.
    if (v.fadeTotal > 0)
        v.velocityGain *= (float) v.fadeLeft / (float) v.fadeTotal;

    v.fadeTotal = samples;
    v.fadeLeft = samples;
}

void DrumKitProcessor::startTail (Voice& v)
{
    if (! v.active || v.lastGain <= 0.0f)
        return;

    v.tailActive = true;
    v.tailPad = v.pad;
    v.tailOutChannel = v.outChannel;
    v.tailPosition = v.position;
    v.tailEndSample = v.endSample;
    v.tailGain = v.lastGain;
    v.tailLeft = stealFadeSamples;
}

void DrumKitProcessor::handleNoteOn (int pad, float velocity)
{
    auto& p = pads[(size_t) pad];
    p.triggerCount.fetch_add (1, std::memory_order_relaxed);
    p.lastVelocity.store (velocity, std::memory_order_relaxed);

    const auto* slot = blockSlots[(size_t) pad];
    if (slot == nullptr || slot->buffer == nullptr)
        return;   // an empty pad still flashes, it just makes no sound

    const int length = slot->buffer->getNumSamples();
    if (length <= 0)
        return;

    // Choke: every other sounding voice in this pad's group fades from this
    // note-on's own offset (renderSegment has already rendered up to it).
    const int group = p.choke.load (std::memory_order_relaxed);
    if (group > 0)
        for (auto& v : voices)
            if (v.active && v.pad != pad && v.chokeGroup == group)
                startFade (v, chokeFadeSamples);

    // Retrigger cuts this pad's sounding voice through the steal fade.
    for (auto& v : voices)
        if (v.active && v.pad == pad)
            startFade (v, stealFadeSamples);

    Voice* target = nullptr;
    for (auto& v : voices)
        if (! v.active) { target = &v; break; }

    if (target == nullptr)
    {
        // Pool full: the oldest voice already fading, else the oldest.
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto& v : voices)
            if (v.fadeTotal > 0 && v.order < oldest) { oldest = v.order; target = &v; }

        if (target == nullptr)
            for (auto& v : voices)
                if (v.order < oldest) { oldest = v.order; target = &v; }

        if (target == nullptr)
            return;

        startTail (*target);
    }

    const auto incFor = [this] (double seconds)
    {
        return seconds > 0.0 ? (float) (1.0 / (seconds * currentSampleRate)) : 1.0f;
    };

    const float start = juce::jlimit (0.0f, 1.0f, p.startFraction.load (std::memory_order_relaxed));
    const float end = juce::jlimit (0.0f, 1.0f, p.endFraction.load (std::memory_order_relaxed));
    const double endSample = juce::jlimit (1.0, (double) length, (double) end * length);
    const double startSample = juce::jlimit (0.0, endSample - 1.0, (double) start * length);

    const float amount = p.velocityAmount.load (std::memory_order_relaxed);
    const float decayMs = p.decayMs.load (std::memory_order_relaxed);

    auto& v = *target;
    v.active = true;
    v.pad = pad;
    v.outChannel = p.output.load (std::memory_order_relaxed) == (int) Output::Port ? 2 + 2 * pad : 0;
    v.gate = p.mode.load (std::memory_order_relaxed) == (int) Mode::Gate;
    v.chokeGroup = group;
    v.position = startSample;
    v.endSample = endSample;
    v.velocityGain = 1.0f + (velocity - 1.0f) * amount;
    v.stage = Stage::Attack;
    v.level = 0.0f;
    v.progress = 0.0f;
    v.attackInc = incFor (p.attackMs.load (std::memory_order_relaxed) / 1000.0);
    v.decayOff = decayMs >= decayOffMs - 0.5f;
    v.decayInc = incFor (decayMs / 1000.0);
    v.releaseInc = incFor (juce::jmax (minReleaseMs, p.releaseMs.load (std::memory_order_relaxed)) / 1000.0);
    v.releaseStartLevel = 0.0f;
    v.lastGain = 0.0f;
    v.order = ++nextOrder;
    v.fadeTotal = 0;
    v.fadeLeft = 0;
}

void DrumKitProcessor::handleNoteOff (int pad)
{
    for (auto& v : voices)
    {
        if (! v.active || v.pad != pad || ! v.gate || v.stage == Stage::Release)
            continue;

        v.stage = Stage::Release;
        v.progress = 0.0f;
        v.releaseStartLevel = v.level;
    }
}

void DrumKitProcessor::renderSegment (int from, int to)
{
    const int len = to - from;
    if (len <= 0)
        return;

    for (int pad = 0; pad < numPads; ++pad)
    {
        auto& p = pads[(size_t) pad];

        std::array<int, numVoices> voiceIdx;
        std::array<int, numVoices> tailIdx;
        int numVoiceIdx = 0;
        int numTailIdx = 0;

        for (int k = 0; k < numVoices; ++k)
        {
            const auto& v = voices[(size_t) k];
            if (v.active && v.pad == pad)
                voiceIdx[(size_t) numVoiceIdx++] = k;
            if (v.tailActive && v.tailPad == pad)
                tailIdx[(size_t) numTailIdx++] = k;
        }

        if (numVoiceIdx == 0 && numTailIdx == 0)
        {
            p.gain.skip (len);
            p.pan.skip (len);
            p.tune.skip (len);
            continue;
        }

        const auto* slot = blockSlots[(size_t) pad];
        const auto* sample = slot != nullptr ? slot->buffer.get() : nullptr;
        if (sample == nullptr || sample->getNumSamples() <= 0)
        {
            for (int n = 0; n < numVoiceIdx; ++n)
                voices[(size_t) voiceIdx[(size_t) n]].active = false;
            for (int n = 0; n < numTailIdx; ++n)
                voices[(size_t) tailIdx[(size_t) n]].tailActive = false;
            p.gain.skip (len);
            p.pan.skip (len);
            p.tune.skip (len);
            continue;
        }

        const int length = sample->getNumSamples();
        const float* srcL = sample->getReadPointer (0);
        const float* srcR = sample->getReadPointer (juce::jmin (1, sample->getNumChannels() - 1));
        const double baseRate = slot->sourceSampleRate / currentSampleRate;

        // Linear-interpolated stereo read; a mono source feeds both ears.
        const auto read = [length, srcL, srcR] (double position, float& outL, float& outR)
        {
            const int p0 = juce::jlimit (0, length - 1, (int) position);
            const int p1 = juce::jmin (p0 + 1, length - 1);
            const float frac = juce::jlimit (0.0f, 1.0f, (float) (position - (double) p0));
            outL = srcL[p0] + frac * (srcL[p1] - srcL[p0]);
            outR = srcR[p0] + frac * (srcR[p1] - srcR[p0]);
        };

        const auto write = [this] (int channel, int i, float valueL, float valueR)
        {
            if (channel + 1 < blockOutChannels)
            {
                outPointers[(size_t) channel][i] += valueL;
                outPointers[(size_t) channel + 1][i] += valueR;
            }
        };

        for (int i = from; i < to; ++i)
        {
            const float g = p.gain.getNextValue();
            const float pan = p.pan.getNextValue();
            const float t = p.tune.getNextValue();

            if (t != p.lastTune)
            {
                p.lastTune = t;
                p.tuneRatio = std::pow (2.0, (double) t / 12.0);
            }

            const double rate = baseRate * p.tuneRatio;
            // PanProcessor's linear balance, as the Sampler uses.
            const float leftGain = g * (1.0f - juce::jmax (0.0f, pan));
            const float rightGain = g * (1.0f + juce::jmin (0.0f, pan));

            for (int n = 0; n < numVoiceIdx; ++n)
            {
                auto& v = voices[(size_t) voiceIdx[(size_t) n]];
                if (! v.active)
                    continue;

                switch (v.stage)
                {
                    case Stage::Attack:
                        v.progress += v.attackInc;
                        if (v.progress >= 1.0f)
                        {
                            v.level = 1.0f;
                            v.progress = 0.0f;
                            v.stage = v.decayOff ? Stage::Hold : Stage::Decay;
                        }
                        else
                        {
                            v.level = v.progress;
                        }
                        break;

                    case Stage::Decay:
                        v.progress += v.decayInc;
                        if (v.progress >= 1.0f)
                        {
                            v.active = false;
                            continue;
                        }
                        v.level = exponentialFall (v.progress);
                        break;

                    case Stage::Hold:
                        v.level = 1.0f;
                        break;

                    case Stage::Release:
                        v.progress += v.releaseInc;
                        if (v.progress >= 1.0f)
                        {
                            v.active = false;
                            continue;
                        }
                        v.level = v.releaseStartLevel * exponentialFall (v.progress);
                        break;
                }

                float endFade = 1.0f;
                const double remaining = (v.endSample - v.position) / rate;
                if (remaining < declickSamples)
                    endFade = (float) juce::jmax (0.0, remaining / declickSamples);

                float fade = 1.0f;
                if (v.fadeTotal > 0)
                    fade = (float) v.fadeLeft / (float) v.fadeTotal;

                const float voiceGain = v.velocityGain * v.level * endFade * fade;
                v.lastGain = voiceGain;

                float sL = 0.0f, sR = 0.0f;
                read (v.position, sL, sR);
                write (v.outChannel, i, sL * voiceGain * leftGain, sR * voiceGain * rightGain);

                v.position += rate;
                if (v.position >= v.endSample)
                    v.active = false;
                if (v.fadeTotal > 0 && --v.fadeLeft <= 0)
                    v.active = false;
            }

            for (int n = 0; n < numTailIdx; ++n)
            {
                auto& v = voices[(size_t) tailIdx[(size_t) n]];
                if (! v.tailActive)
                    continue;

                if (v.tailPosition < v.tailEndSample)
                {
                    const float tailGain = v.tailGain * (float) v.tailLeft / (float) stealFadeSamples;
                    float sL = 0.0f, sR = 0.0f;
                    read (v.tailPosition, sL, sR);
                    write (v.tailOutChannel, i, sL * tailGain * leftGain, sR * tailGain * rightGain);
                    v.tailPosition += rate;
                }

                if (--v.tailLeft <= 0 || v.tailPosition >= v.tailEndSample)
                    v.tailActive = false;
            }
        }
    }
}

void DrumKitProcessor::publishLiveState()
{
    for (int pad = 0; pad < numPads; ++pad)
    {
        const Voice* newest = nullptr;
        for (const auto& v : voices)
            if (v.active && v.pad == pad && (newest == nullptr || v.order > newest->order))
                newest = &v;

        const auto* slot = blockSlots[(size_t) pad];
        const int length = slot != nullptr && slot->buffer != nullptr ? slot->buffer->getNumSamples() : 0;

        pads[(size_t) pad].playbackFraction.store (newest != nullptr && length > 0
                                                       ? (float) (newest->position / (double) length)
                                                       : -1.0f,
                                                   std::memory_order_relaxed);
    }
}

void DrumKitProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    const int numSamples = buffer.getNumSamples();
    blockOutChannels = juce::jmin (buffer.getNumChannels(), numOutputChannels);
    for (int c = 0; c < blockOutChannels; ++c)
        outPointers[(size_t) c] = buffer.getWritePointer (c);

    // Each pad's latest slot is claimed once and held for the block. A new
    // sample can be shorter than the one a ringing voice measured its
    // position against, so that pad's voices and tails stop, as in
    // SamplerProcessor.
    for (int pad = 0; pad < numPads; ++pad)
    {
        auto& p = pads[(size_t) pad];
        if (p.samples.acquireLatest())
        {
            for (auto& v : voices)
            {
                if (v.active && v.pad == pad)
                    v.active = false;
                if (v.tailActive && v.tailPad == pad)
                    v.tailActive = false;
            }
        }
        blockSlots[(size_t) pad] = &p.samples.readBuffer();

        p.gain.beginBlock();
        p.pan.beginBlock();
        p.tune.beginBlock();
    }

    // Audition hits from the UI, applied at offset 0 ahead of the block's
    // own MIDI, see the class's audition DESIGN NOTE.
    if (const int ready = auditionFifo.getNumReady(); ready > 0)
    {
        const auto scope = auditionFifo.read (ready);
        const auto apply = [this] (const Audition& a)
        {
            if (a.noteOn)
                handleNoteOn (a.pad, a.velocity);
            else
                handleNoteOff (a.pad);
        };
        for (int i = 0; i < scope.blockSize1; ++i)
            apply (auditionRing[(size_t) (scope.startIndex1 + i)]);
        for (int i = 0; i < scope.blockSize2; ++i)
            apply (auditionRing[(size_t) (scope.startIndex2 + i)]);
    }

    // Render up to each MIDI event's own offset, then apply it, so a choke
    // or retrigger starts exactly at its note-on.
    int cursor = 0;
    for (const auto metadata : midi)
    {
        const int position = juce::jlimit (0, numSamples, metadata.samplePosition);
        renderSegment (cursor, position);
        cursor = juce::jmax (cursor, position);

        const auto msg = metadata.getMessage();
        if (msg.isNoteOn())
        {
            const int pad = msg.getNoteNumber() - firstNote;
            if (pad >= 0 && pad < numPads)
                handleNoteOn (pad, msg.getFloatVelocity());
        }
        else if (msg.isNoteOff())
        {
            const int pad = msg.getNoteNumber() - firstNote;
            if (pad >= 0 && pad < numPads)
                handleNoteOff (pad);
        }
        else if (msg.isAllNotesOff())
        {
            for (int pad = 0; pad < numPads; ++pad)
                handleNoteOff (pad);
        }
        else if (msg.isAllSoundOff())
        {
            for (auto& v : voices)
                startFade (v, stealFadeSamples);
        }
    }

    renderSegment (cursor, numSamples);
    publishLiveState();
}

} // namespace loom
