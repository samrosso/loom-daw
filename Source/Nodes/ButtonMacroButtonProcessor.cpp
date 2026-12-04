#include "ButtonMacroButtonProcessor.h"

#include "../Graph/ModulationRouter.h"

namespace loom
{

ButtonMacroButtonProcessor::ButtonMacroButtonProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see MacroProcessor.cpp's identical constructor
{
}

void ButtonMacroButtonProcessor::prepareToPlay (double, int) {}

void ButtonMacroButtonProcessor::releaseResources() {}

void ButtonMacroButtonProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // no audio buses/channels - matches MidiSwitchOutputProcessor's own defensive clear
    midi.clear();

    const int numSamples = buffer.getNumSamples();
    const bool isDown = down.load (std::memory_order_relaxed);

    if (outputCell != nullptr && numSamples > 0)
    {
        const int toWrite = juce::jmin (numSamples, SourceValueBlock::maxSamples);

        // Every sample gets the same value - a button's Control Out is a
        // static source for the whole block, no per-sample curve to
        // reproduce. Filling the whole block (not just numSamples/last())
        // is what lets ModulationRouter::deliverBlock's flatness gate
        // recognize it as flat and take its cheap single-setParamValue
        // path - see MacroProcessor.cpp's own identical comment.
        const float value = isDown ? 1.0f : 0.0f;

        for (int i = 0; i < toWrite; ++i)
            outputCell->samples[(size_t) i] = value;

        outputCell->numSamples = toWrite;
    }

    // Note On/Off only on the actual press/release EDGE, at sample offset 0
    // - a press+release pair both landing inside one block can be silently
    // collapsed and produce no Note On/Off pair at all, an accepted,
    // documented scope cut (see the design spec's "Press-timing mechanism"
    // decision) rather than a lossless queue like MidiControllerHub's own.
    if (isDown != lastBlockDown)
    {
        if (isDown)
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, 1.0f), 0);
        else
            midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);

        lastBlockDown = isDown;
    }
}

} // namespace loom
