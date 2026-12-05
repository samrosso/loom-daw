#pragma once

#include "MidiNoteActivity.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

/**
    Reshapes Note On velocity, NodeKind::MidiVelocity.
    Never below 1, since 0 means Note Off.
*/
class MidiVelocityProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t scaleParamId = 1;
    static constexpr uint32_t offsetParamId = 2;
    static constexpr uint32_t minParamId = 3;
    static constexpr uint32_t maxParamId = 4;

    // MidiVelocityTraits.cpp builds ranges from these.
    static constexpr float maxScale = 2.0f;
    static constexpr int maxOffset = 127;
    static constexpr int minVelocity = 1;
    static constexpr int maxVelocity = 127;

    MidiVelocityProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Pure, public for tests.
    [[nodiscard]] int mapVelocity (int incoming) const noexcept;

    // Message thread. Note Ons since the last call.
    [[nodiscard]] MidiNoteActivityState readNoteActivity() noexcept { return noteActivity.read(); }

    const juce::String getName() const override { return "MIDI Velocity"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    std::atomic<float> scale { 1.0f };
    std::atomic<int> offset { 0 };
    std::atomic<int> minOut { minVelocity };
    std::atomic<int> maxOut { maxVelocity };

    // Sized once; copied, never swapped.
    juce::MidiBuffer scratchOutput;

    MidiNoteActivityRing noteActivity;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiVelocityProcessor)
};

} // namespace loom
