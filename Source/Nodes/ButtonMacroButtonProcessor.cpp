#include "ButtonMacroButtonProcessor.h"

#include "../Graph/ModulationRouter.h"

namespace loom
{

ButtonMacroButtonProcessor::ButtonMacroButtonProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses
{
}

void ButtonMacroButtonProcessor::prepareToPlay (double, int) {}

void ButtonMacroButtonProcessor::releaseResources() {}

void ButtonMacroButtonProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, no buses
    midi.clear();

    const int numSamples = buffer.getNumSamples();
    const bool isDown = down.load (std::memory_order_relaxed);

    if (outputCell != nullptr && numSamples > 0)
    {
        const int toWrite = juce::jmin (numSamples, SourceValueBlock::maxSamples);

        // Fill the whole block so deliverBlock sees it flat.
        const float value = isDown ? 1.0f : 0.0f;

        for (int i = 0; i < toWrite; ++i)
            outputCell->samples[(size_t) i] = value;

        outputCell->numSamples = toWrite;
    }

    // Edges only. A press and release inside one block
    // may collapse. Accepted.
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
