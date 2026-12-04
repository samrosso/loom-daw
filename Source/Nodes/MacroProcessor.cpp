#include "MacroProcessor.h"

#include "../Graph/ModulationRouter.h"

namespace loom
{

MacroProcessor::MacroProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses
{
    for (auto& v : values)
        v.store (0.0f, std::memory_order_relaxed);

    outputCells.fill (nullptr);
}

void MacroProcessor::prepareToPlay (double, int) {}

void MacroProcessor::releaseResources() {}

void MacroProcessor::setOutputCell (int knobIndex, SourceValueBlock* cell) noexcept
{
    if (knobIndex >= 1 && knobIndex <= maxKnobs)
        outputCells[(size_t) (knobIndex - 1)] = cell;
}

void MacroProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const int toWrite = juce::jmin (numSamples, SourceValueBlock::maxSamples);

    for (int knob = 0; knob < maxKnobs; ++knob)
    {
        auto* cell = outputCells[(size_t) knob];
        if (cell == nullptr)
            continue;

        // Fill the block so deliverBlock sees it flat.
        const float value = values[(size_t) knob].load (std::memory_order_relaxed);

        for (int i = 0; i < toWrite; ++i)
            cell->samples[(size_t) i] = value;

        cell->numSamples = toWrite;
    }
}

void MacroProcessor::setParamValue (uint32_t paramId, float value)
{
    // paramId is the 1-based knob; unknown ids ignored.
    const int knob = (int) paramId;
    if (knob < 1 || knob > maxKnobs)
        return;

    values[(size_t) (knob - 1)].store (juce::jlimit (-1.0f, 1.0f, value), std::memory_order_relaxed);
}

} // namespace loom
