#pragma once

#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    1..16 knobs as control sources, NodeKind::Macro.
    Knob N is param id N and port id N.

    DESIGN NOTE: router-owned cells, so routes never dangle.
    DESIGN NOTE: bipolar [-1, 1], per the user.
    DESIGN NOTE: full-block fill keeps delivery cheap.
*/
class MacroProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    // Hard bound: sizes outputCells.
    static constexpr int maxKnobs = 16;

    // Knob N: param id and port id N.
    static constexpr uint32_t paramIdForKnob (int knobIndex) noexcept { return (uint32_t) knobIndex; }
    static constexpr PortId portIdForKnob (int knobIndex) noexcept { return (PortId) knobIndex; }

    MacroProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. 1-based; cells may be null.
    void setOutputCell (int knobIndex, SourceValueBlock* cell) noexcept;

    const juce::String getName() const override { return "Macro"; }
private:
    // Index 0 = knob 1. Message writes, audio reads.
    std::array<std::atomic<float>, maxKnobs> values {};

    // Not owned. Null when unwired.
    std::array<SourceValueBlock*, maxKnobs> outputCells {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MacroProcessor)
};

} // namespace loom
