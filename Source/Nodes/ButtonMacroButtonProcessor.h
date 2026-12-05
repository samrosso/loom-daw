#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    One momentary button of NodeKind::ButtonMacro.
    One processor per button: each node has one MIDI out.

    On each edge: Control Out is a flat 0/1 gate.
    Midi Out sends note 60 On or Off.

    `down` is written by the message thread.
    No params, so no ParameterizedNode.
*/
class ButtonMacroButtonProcessor final : public juce::AudioProcessor
{
public:
    // GraphModel refuses to grow past this.
    static constexpr int maxButtons = 16;

    // Port ids derive from the button id.
    static constexpr PortId controlOutPortId (uint32_t buttonId) noexcept
    {
        return (PortId) (2 * buttonId - 1);
    }

    static constexpr PortId midiOutPortId (uint32_t buttonId) noexcept
    {
        return (PortId) (2 * buttonId);
    }

    // Inverse of the two port id helpers above.
    static constexpr uint32_t buttonIdForPort (PortId portId) noexcept
    {
        return (uint32_t) ((portId + 1) / 2);
    }

    ButtonMacroButtonProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message thread. No params or undo involved.
    void setDown (bool isDown) noexcept { down.store (isDown, std::memory_order_relaxed); }

    // Set once. Routes hold pointers, so cells are external.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    const juce::String getName() const override { return "Button Macro (button)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    std::atomic<bool> down { false };

    // Not owned. Null until wired.
    SourceValueBlock* outputCell = nullptr;

    // Audio-thread edge detection.
    bool lastBlockDown = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ButtonMacroButtonProcessor)
};

} // namespace loom
