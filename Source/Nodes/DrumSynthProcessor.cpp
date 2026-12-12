#include "DrumSynthProcessor.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace loom
{

using namespace drumsynth;

namespace
{
    // Soft knee from -1 dBFS, never past 0 dBFS.
    float safetyClip (float x) noexcept
    {
        constexpr float knee = 0.891251f;
        constexpr float span = 1.0f - knee;
        const float a = std::abs (x);
        if (a <= knee)
            return x;
        return std::copysign (knee + span * std::tanh ((a - knee) / span), x);
    }
}

DrumSynthChokeProcessor::DrumSynthChokeProcessor (std::shared_ptr<DrumSynthChokeInput> sharedInput)
    : NodeProcessorBase (BusesProperties()),
      input (std::move (sharedInput))
{
}

void DrumSynthChokeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    if (input != nullptr)
    {
        auto& slot = input->exchange.beginPublish();
        slot.numSamples = buffer.getNumSamples();
        for (const auto metadata : midi)
        {
            MidiSwitchInputSlot::Event e;
            if (e.assign (metadata.samplePosition, metadata.data, metadata.numBytes) && e.isNoteOn())
                slot.push (metadata.samplePosition, metadata.data, metadata.numBytes);
        }
        input->exchange.commitPublish();
    }

    // The ordering connection must carry no events.
    midi.clear();
}

std::vector<ParamDescriptor> DrumSynthProcessor::makeAddedParams()
{
    std::vector<ParamDescriptor> params {
        { chokeNoteParamId, "Choke Note", (float) chokeAnyNote, { (float) chokeAnyNote, 127.0f }, true },
    };
    for (auto& p : params)
        p.resetValue = p.defaultValue;
    return params;
}

DrumSynthProcessor::DrumSynthProcessor()
    : NodeProcessorBase (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
      chokeInput (std::make_shared<DrumSynthChokeInput>())
{
    for (int type = 0; type < numTypes; ++type)
    {
        const auto& spec = typeSpecs[(size_t) type];
        for (int local = 0; local < spec.numKnobs; ++local)
        {
            const auto slot = (size_t) slotOf (type, local);
            knobValues[slot].store (spec.knobs[(size_t) local].defaultValue);
            liveKnobs[slot].setCurrentAndTargetValue (spec.knobs[(size_t) local].defaultValue);
        }
    }

    const auto& kick = typeSpecs[0];
    rootNote.store (kick.root);
    voiceLimit.store (kick.voices);
    keyTrack.store (kick.keyTrack);
}

bool DrumSynthProcessor::isLiveSlot (int slot) const noexcept
{
    const int type = slot / (int) idsPerType;
    const int local = slot % (int) idsPerType;
    const auto& spec = typeSpecs[(size_t) type];
    return local < spec.numKnobs && spec.knobs[(size_t) local].live;
}

void DrumSynthProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    const int block = juce::jmax (1, samplesPerBlock);

    level.prepare (currentSampleRate, block);
    pan.prepare (currentSampleRate, block);
    tune.prepare (currentSampleRate, block);
    for (int slot = 0; slot < numSoundSlots; ++slot)
        if (isLiveSlot (slot))
            liveKnobs[(size_t) slot].prepare (currentSampleRate, block);

    mixScratch.assign ((size_t) block, 0.0f);
    for (auto& v : voices)
        v = Voice {};

    stealFadeSamples = juce::jmax (1, juce::roundToInt (stealFadeSeconds * currentSampleRate));
    chokeFadeSamples = juce::jmax (1, juce::roundToInt (chokeFadeSeconds * currentSampleRate));

    pitchWheel = 0.0f;
    bendSemitones.reset (currentSampleRate, bendSmoothSeconds);
    bendSemitones.setCurrentAndTargetValue (0.0f);
    blockTune = tune.getTargetValue();

    appliedType = clampType (typeValue.load (std::memory_order_relaxed));
    for (int local = 0; local < maxKnobs; ++local)
        currentKnobs[(size_t) local] = knobValues[(size_t) slotOf (appliedType, local)].load (std::memory_order_relaxed);
}

void DrumSynthProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case typeParamId:      typeValue.store (clampType (juce::roundToInt (value))); return;
        case levelParamId:     level.setTargetDecibels (value, levelRange); return;
        case panParamId:       pan.setTargetValue (juce::jlimit (-1.0f, 1.0f, value)); return;
        case velocityParamId:  velocityAmount.store (juce::jlimit (0.0f, 1.0f, value)); return;
        case rootParamId:      rootNote.store (juce::jlimit (0, 127, juce::roundToInt (value))); return;
        case listenParamId:    rootOnly.store (value >= 0.5f); return;
        case keyTrackParamId:  keyTrack.store (juce::jlimit (0.0f, 1.0f, value)); return;
        case tuneParamId:      tune.setTargetValue (juce::jlimit (-24.0f, 24.0f, value)); return;
        case voicesParamId:    voiceLimit.store (juce::jlimit (1, maxVoices, juce::roundToInt (value))); return;
        case bendRangeParamId: bendRange.store ((float) juce::jlimit (0, 24, juce::roundToInt (value))); return;
        case chokeNoteParamId: chokeNote.store (juce::jlimit (chokeAnyNote, 127, juce::roundToInt (value))); return;
        default: break;
    }

    if (const auto decoded = decodeSoundParamId (paramId))
    {
        const auto& knob = typeSpecs[(size_t) decoded->type].knobs[(size_t) decoded->local];
        const float clamped = juce::jlimit (knob.min, knob.max, value);
        const auto slot = (size_t) slotOf (decoded->type, decoded->local);
        knobValues[slot].store (clamped);
        if (knob.live)
            liveKnobs[slot].setTargetValue (clamped);
    }
}

void DrumSynthProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (values == nullptr || numSamples <= 0)
        return;

    switch (paramId)
    {
        case levelParamId: level.pushRampDecibels (values, numSamples, levelRange); return;
        case panParamId:   pan.pushRamp (values, numSamples); return;
        case tuneParamId:  tune.pushRamp (values, numSamples); return;
        default: break;
    }

    if (const auto decoded = decodeSoundParamId (paramId))
    {
        const auto slot = (size_t) slotOf (decoded->type, decoded->local);
        if (typeSpecs[(size_t) decoded->type].knobs[(size_t) decoded->local].live)
        {
            liveKnobs[slot].pushRamp (values, numSamples);
            knobValues[slot].store (values[numSamples - 1]);
            return;
        }
    }

    ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

bool DrumSynthProcessor::wantsRamp (uint32_t paramId) const
{
    if (paramId == levelParamId || paramId == panParamId || paramId == tuneParamId)
        return true;

    const auto decoded = decodeSoundParamId (paramId);
    return decoded.has_value() && typeSpecs[(size_t) decoded->type].knobs[(size_t) decoded->local].live;
}

void DrumSynthProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case levelParamId: level.setModulationMode (mode); return;
        case panParamId:   pan.setModulationMode (mode); return;
        case tuneParamId:  tune.setModulationMode (mode); return;
        default: break;
    }

    if (const auto decoded = decodeSoundParamId (paramId))
        if (typeSpecs[(size_t) decoded->type].knobs[(size_t) decoded->local].live)
            liveKnobs[(size_t) slotOf (decoded->type, decoded->local)].setModulationMode (mode);
}

void DrumSynthProcessor::pushAudition (int note, float velocity)
{
    const auto scope = auditionFifo.write (1);
    if (scope.blockSize1 + scope.blockSize2 < 1)
    {
        juce::Logger::writeToLog ("DrumSynthProcessor: audition queue full, hit dropped");
        return;
    }

    const int index = scope.blockSize1 > 0 ? scope.startIndex1 : scope.startIndex2;
    auditionRing[(size_t) index] = { juce::jlimit (0, 127, note), juce::jlimit (0.0f, 1.0f, velocity) };
}

void DrumSynthProcessor::readKnobs (int type, Knobs& out) const noexcept
{
    if (type == appliedType)
    {
        out = currentKnobs;
        return;
    }

    for (int local = 0; local < maxKnobs; ++local)
        out[(size_t) local] = knobValues[(size_t) slotOf (type, local)].load (std::memory_order_relaxed);
}

void DrumSynthProcessor::advanceLiveKnobs (int numSamples) noexcept
{
    const auto& spec = typeSpecs[(size_t) appliedType];
    for (int local = 0; local < spec.numKnobs; ++local)
    {
        const auto slot = (size_t) slotOf (appliedType, local);
        if (spec.knobs[(size_t) local].live)
        {
            currentKnobs[(size_t) local] = liveKnobs[slot].getNextValue();
            liveKnobs[slot].skip (numSamples - 1);
        }
        else
        {
            currentKnobs[(size_t) local] = knobValues[slot].load (std::memory_order_relaxed);
        }
    }

    blockTune = tune.getNextValue() + bendSemitones.getNextValue();
    tune.skip (numSamples - 1);
    bendSemitones.skip (numSamples - 1);
}

float DrumSynthProcessor::pitchRatioFor (const Voice& v) const noexcept
{
    return std::exp2 ((v.keySemis + blockTune) * (1.0f / 12.0f));
}

void DrumSynthProcessor::fadeVoice (Voice& v, int samples) noexcept
{
    if (! v.dsp.active() || v.fading)
        return;
    v.fading = true;
    v.fadeLeft = samples;
    v.fadeTotal = samples;
}

void DrumSynthProcessor::fadeAll (int samples) noexcept
{
    for (auto& v : voices)
        fadeVoice (v, samples);
}

void DrumSynthProcessor::handleNoteOn (int note, float velocity, bool ignoreListen)
{
    const int root = rootNote.load (std::memory_order_relaxed);
    if (! ignoreListen && rootOnly.load (std::memory_order_relaxed) && note != root)
        return;

    // Over the limit: fade the oldest sounding voice.
    const int limit = juce::jlimit (1, maxVoices, voiceLimit.load (std::memory_order_relaxed));
    for (;;)
    {
        int sounding = 0;
        Voice* oldest = nullptr;
        for (auto& v : voices)
        {
            if (! v.dsp.active() || v.fading)
                continue;
            ++sounding;
            if (oldest == nullptr || v.order < oldest->order)
                oldest = &v;
        }
        if (sounding < limit || oldest == nullptr)
            break;
        fadeVoice (*oldest, stealFadeSamples);
    }

    // A free slot, else the oldest fading tail.
    Voice* target = nullptr;
    for (auto& v : voices)
        if (! v.dsp.active()) { target = &v; break; }
    if (target == nullptr)
        for (auto& v : voices)
            if (target == nullptr || v.order < target->order)
                target = &v;

    const float depth = juce::jlimit (0.0f, 1.0f, velocityAmount.load (std::memory_order_relaxed));
    target->fading = false;
    target->velocityGain = 1.0f - depth * (1.0f - velocity);
    target->keySemis = (float) (note - root) * juce::jlimit (0.0f, 1.0f, keyTrack.load (std::memory_order_relaxed));
    target->order = ++nextOrder;

    nextSeed = nextSeed * 1664525u + 1013904223u;
    Knobs knobs;
    readKnobs (appliedType, knobs);
    target->dsp.start ((DrumType) appliedType, knobs, pitchRatioFor (*target), (float) currentSampleRate, nextSeed);
}

void DrumSynthProcessor::renderSegment (int from, int to) noexcept
{
    const int length = to - from;
    if (length <= 0)
        return;

    float* out = mixScratch.data() + from;
    for (auto& v : voices)
    {
        if (! v.dsp.active())
            continue;

        if (! v.fading)
        {
            v.dsp.render (out, length, v.velocityGain, 0.0f);
            continue;
        }

        const int n = juce::jmin (length, v.fadeLeft);
        const float total = (float) v.fadeTotal;
        v.dsp.render (out, n, v.velocityGain * (float) v.fadeLeft / total, -v.velocityGain / total);
        v.fadeLeft -= n;
        if (v.fadeLeft <= 0)
        {
            v.dsp.stop();
            v.fading = false;
        }
    }
}

void DrumSynthProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    const int numSamples = buffer.getNumSamples();
    const int outChannels = buffer.getNumChannels();

    // A new Type rings out the old one's voices.
    if (const int type = clampType (typeValue.load (std::memory_order_relaxed)); type != appliedType)
    {
        fadeAll (chokeFadeSamples);
        appliedType = type;
        for (int local = 0; local < maxKnobs; ++local)
            currentKnobs[(size_t) local] = knobValues[(size_t) slotOf (type, local)].load (std::memory_order_relaxed);
    }

    const auto& spec = typeSpecs[(size_t) appliedType];
    for (int local = 0; local < spec.numKnobs; ++local)
        if (spec.knobs[(size_t) local].live)
            liveKnobs[(size_t) slotOf (appliedType, local)].beginBlock();
    level.beginBlock();
    pan.beginBlock();
    tune.beginBlock();
    bendSemitones.setTargetValue (pitchWheel * bendRange.load (std::memory_order_relaxed));

    // Side node rendered first, covering the same samples.
    const auto& choke = chokeInput->exchange.read();
    const int chokeFilter = chokeNote.load (std::memory_order_relaxed);
    int chokeNext = 0;

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();
    bool auditionsPending = auditionFifo.getNumReady() > 0;
    const int chunkSize = (int) mixScratch.size();

    for (int chunk = 0; chunk < numSamples; chunk += chunkSize)
    {
        const int chunkEnd = juce::jmin (numSamples, chunk + chunkSize);
        std::fill (mixScratch.begin(), mixScratch.end(), 0.0f);

        for (int tick = chunk; tick < chunkEnd; tick += DrumVoice::controlInterval)
        {
            const int tickEnd = juce::jmin (chunkEnd, tick + DrumVoice::controlInterval);
            advanceLiveKnobs (tickEnd - tick);

            Knobs knobs;
            for (auto& v : voices)
            {
                if (! v.dsp.active())
                    continue;
                readKnobs ((int) v.dsp.type(), knobs);
                v.dsp.update (knobs, pitchRatioFor (v));
            }

            if (std::exchange (auditionsPending, false))
            {
                const auto scope = auditionFifo.read (auditionFifo.getNumReady());
                for (int i = 0; i < scope.blockSize1; ++i)
                    handleNoteOn (auditionRing[(size_t) (scope.startIndex1 + i)].note,
                                  auditionRing[(size_t) (scope.startIndex1 + i)].velocity, true);
                for (int i = 0; i < scope.blockSize2; ++i)
                    handleNoteOn (auditionRing[(size_t) (scope.startIndex2 + i)].note,
                                  auditionRing[(size_t) (scope.startIndex2 + i)].velocity, true);
            }

            int pos = tick;
            while (pos < tickEnd)
            {
                // Choke first, so a same-offset hit survives.
                while (chokeNext < choke.count && choke.events[(size_t) chokeNext].sampleOffset <= pos)
                {
                    const auto& e = choke.events[(size_t) chokeNext];
                    if (chokeFilter == chokeAnyNote || e.bytes[1] == chokeFilter)
                        fadeAll (chokeFadeSamples);
                    ++chokeNext;
                }

                while (midiIt != midiEnd && (*midiIt).samplePosition <= pos)
                {
                    const auto msg = (*midiIt).getMessage();
                    if (msg.isNoteOn())
                    {
                        handleNoteOn (msg.getNoteNumber(), msg.getFloatVelocity(), false);
                    }
                    else if (msg.isPitchWheel())
                    {
                        pitchWheel = juce::jlimit (-1.0f, 1.0f, (float) (msg.getPitchWheelValue() - 8192) / 8192.0f);
                        bendSemitones.setTargetValue (pitchWheel * bendRange.load (std::memory_order_relaxed));
                    }
                    else if (msg.isResetAllControllers())
                    {
                        pitchWheel = 0.0f;
                        bendSemitones.setTargetValue (0.0f);
                    }
                    else if (msg.isAllSoundOff())
                    {
                        fadeAll (stealFadeSamples);
                    }
                    ++midiIt;
                }

                int next = tickEnd;
                if (midiIt != midiEnd)
                    next = juce::jmin (next, juce::jmax (pos + 1, (*midiIt).samplePosition));
                if (chokeNext < choke.count)
                    next = juce::jmin (next, juce::jmax (pos + 1, choke.events[(size_t) chokeNext].sampleOffset));

                renderSegment (pos - chunk, next - chunk);
                pos = next;
            }
        }

        for (int i = chunk; i < chunkEnd; ++i)
        {
            const float g = level.getNextValue();
            const float p = pan.getNextValue();
            const float x = mixScratch[(size_t) (i - chunk)];
            if (outChannels > 0) buffer.setSample (0, i, safetyClip (x * g * (1.0f - juce::jmax (0.0f, p))));
            if (outChannels > 1) buffer.setSample (1, i, safetyClip (x * g * (1.0f + juce::jmin (0.0f, p))));
        }
    }

    chokeInput->exchange.consume();
}

} // namespace loom
