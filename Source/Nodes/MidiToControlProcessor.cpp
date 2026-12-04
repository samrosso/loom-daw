#include "MidiToControlProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

float MidiToControlProcessor::mapPitch (int note, int low, int high) noexcept
{
    if (low == high)
        return note >= low ? 1.0f : 0.0f;
    return juce::jlimit (0.0f, 1.0f, (float) (note - low) / (float) (high - low));
}

float MidiToControlProcessor::mapBend (int pitchWheelValue) noexcept
{
    const int offset = juce::jlimit (0, 16383, pitchWheelValue) - 8192;
    return offset >= 0 ? (float) offset / 8191.0f : (float) offset / 8192.0f;
}

float MidiToControlProcessor::smoothingCoefficient (float ms, double sampleRate) noexcept
{
    if (ms <= 0.0f || sampleRate <= 0.0)
        return 0.0f;
    return (float) std::exp (-1.0 / ((double) ms * 0.001 * sampleRate));
}

MidiToControlProcessor::MidiToControlProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses, like LfoProcessor
{
}

void MidiToControlProcessor::prepareToPlay (double sampleRate, int)
{
    hostRate = sampleRate > 0.0 ? sampleRate : 44100.0;
}

void MidiToControlProcessor::releaseResources() {}

std::array<float, MidiToControlProcessor::numOutputs> MidiToControlProcessor::getDisplayValues() const noexcept
{
    std::array<float, numOutputs> out {};
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = displayValues[i].load (std::memory_order_relaxed);
    return out;
}

void MidiToControlProcessor::pushHeld (int note) noexcept
{
    removeHeld (note);
    if (heldCount < (int) heldStack.size())
        heldStack[(size_t) heldCount++] = (uint8_t) note;
}

void MidiToControlProcessor::removeHeld (int note) noexcept
{
    for (int i = 0; i < heldCount; ++i)
    {
        if (heldStack[(size_t) i] != note)
            continue;
        for (int j = i + 1; j < heldCount; ++j)
            heldStack[(size_t) (j - 1)] = heldStack[(size_t) j];
        --heldCount;
        return;
    }
}

void MidiToControlProcessor::setPitchNote (int note) noexcept
{
    pitchNote = note;
    // Poly pressure follows the note Pitch shows, see the header.
    if (pressureIsPoly)
        targets[aftertouch] = polyPressure[(size_t) note];
}

void MidiToControlProcessor::handleMessage (const juce::MidiMessage& msg) noexcept
{
    if (msg.isNoteOn())
    {
        const int note = juce::jlimit (0, 127, msg.getNoteNumber());
        pushHeld (note);
        polyPressure[(size_t) note] = 0.0f;   // a fresh key press starts with no pressure
        setPitchNote (note);
        targets[velocity] = (float) msg.getVelocity() / 127.0f;
    }
    else if (msg.isNoteOff())
    {
        const int note = juce::jlimit (0, 127, msg.getNoteNumber());
        removeHeld (note);
        // Last-note priority: fall back to the newest note still held. With
        // nothing held, Pitch keeps its last note, see the header.
        if (heldCount > 0)
            setPitchNote (heldStack[(size_t) heldCount - 1]);
    }
    else if (msg.isAllNotesOff() || msg.isAllSoundOff())
    {
        heldCount = 0;
    }

    if (msg.isController())
    {
        ccValues[(size_t) juce::jlimit (0, 127, msg.getControllerNumber())] = (float) msg.getControllerValue() / 127.0f;
    }
    else if (msg.isChannelPressure())
    {
        pressureIsPoly = false;
        targets[aftertouch] = (float) msg.getChannelPressureValue() / 127.0f;
    }
    else if (msg.isAftertouch())
    {
        const int note = juce::jlimit (0, 127, msg.getNoteNumber());
        polyPressure[(size_t) note] = (float) msg.getAfterTouchValue() / 127.0f;
        pressureIsPoly = true;
        if (note == pitchNote)
            targets[aftertouch] = polyPressure[(size_t) note];
    }
    else if (msg.isPitchWheel())
    {
        targets[bend] = mapBend (msg.getPitchWheelValue());
    }
}

void MidiToControlProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
    {
        midi.clear();
        return;
    }

    const int low = lowNote.load (std::memory_order_relaxed);
    const int high = highNote.load (std::memory_order_relaxed);
    const int ccIndex = ccNumber.load (std::memory_order_relaxed);
    const float coef = smoothingCoefficient (smoothMs.load (std::memory_order_relaxed), hostRate);

    // Derived targets. A Low/High move remaps the held note, and a CC Number
    // change shows that controller's last value, without waiting for MIDI.
    const auto refreshDerivedTargets = [&]
    {
        if (pitchNote >= 0)
            targets[pitch] = mapPitch (pitchNote, low, high);
        targets[cc] = ccValues[(size_t) ccIndex];
    };
    refreshDerivedTargets();

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();
    const int writable = juce::jmin (numSamples, SourceValueBlock::maxSamples);

    for (int i = 0; i < numSamples; ++i)
    {
        bool changed = false;
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            handleMessage ((*midiIt).getMessage());
            changed = true;
            ++midiIt;
        }
        if (changed)
            refreshDerivedTargets();

        for (size_t o = 0; o < (size_t) numOutputs; ++o)
        {
            const float t = targets[o];
            float v = t + coef * (current[o] - t);
            // Land exactly, so a settled output is flat and the router skips
            // per-sample delivery for it.
            if (std::abs (v - t) < 1.0e-6f)
                v = t;
            current[o] = v;
            if (i < writable && outputCells[o] != nullptr)
                outputCells[o]->samples[(size_t) i] = v;
        }
    }

    for (size_t o = 0; o < (size_t) numOutputs; ++o)
    {
        if (outputCells[o] != nullptr)
        {
            outputCells[o]->numSamples = writable;
            outputCells[o]->extrapolate = false;   // see the header's "router delivery" note
        }
        displayValues[o].store (current[o], std::memory_order_relaxed);
    }

    midi.clear();
}

void MidiToControlProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case ccNumberParamId: ccNumber.store (juce::jlimit (0, 127, (int) std::round (value))); break;
        case lowNoteParamId:  lowNote.store (juce::jlimit (0, 127, (int) std::round (value))); break;
        case highNoteParamId: highNote.store (juce::jlimit (0, 127, (int) std::round (value))); break;
        case smoothParamId:   smoothMs.store (juce::jlimit (0.0f, maxSmoothMs, value)); break;
        default: break;
    }
}

} // namespace loom
