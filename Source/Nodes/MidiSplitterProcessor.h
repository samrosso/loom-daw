#pragma once

#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace loom
{

/**
    NodeKind::MidiSplitter: one MIDI In, 2..8 Outs.
    Modes: Key, Velocity, Channel, Round Robin.
    An owner table sends Note Offs where Ons went.

    DESIGN NOTE: one MIDI pin per node, so outputs are hidden nodes.
    DESIGN NOTE: ordering edges replace a triple buffer.
    blockSerial stops replay while frozen.
    Shrinking clears owners; GraphModel releases held notes.
*/
struct MidiSplitterOutputs
{
    static constexpr int maxOutputs = 8;

    MidiSplitterOutputs();

    // Written, then read later in the same pass.
    std::array<juce::MidiBuffer, maxOutputs> buffers;

    // Bumped once all buffers are filled.
    std::atomic<std::uint64_t> blockSerial { 0 };
};

class MidiSplitterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class Mode { Key = 0, Velocity = 1, Channel = 2, RoundRobin = 3 };

    static constexpr int minOutputs = 2;
    static constexpr int maxOutputs = MidiSplitterOutputs::maxOutputs;

    // MIDI Out N is port N, dense.
    static constexpr std::uint32_t midiInPortId = 9;

    // Out N's params are base + N.
    static constexpr std::uint32_t modeParamId = 1;
    static constexpr std::uint32_t keyParamBase = 100;
    static constexpr std::uint32_t velocityParamBase = 200;
    static constexpr std::uint32_t channelParamBase = 300;

    static constexpr int restChannel = 0;   // takes what no other output does

    MidiSplitterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (std::uint32_t paramId, float value) override;

    // Message thread. Clamped to `[minOutputs, maxOutputs]`.
    void setOutputCount (int count) noexcept;
    [[nodiscard]] int getOutputCount() const noexcept { return outputCount.load (std::memory_order_relaxed); }

    [[nodiscard]] std::shared_ptr<MidiSplitterOutputs> getOutputs() const noexcept { return outputs; }

    // Param kind and output index, or nullopt.
    enum class OutputParam { Key, Velocity, Channel };
    struct DecodedParam { OutputParam param; int index; };
    [[nodiscard]] static std::optional<DecodedParam> decodeOutputParam (std::uint32_t paramId) noexcept;

    // Shared by build and add/remove.
    [[nodiscard]] static PortDescriptor makeOutputPort (int outputNumber);
    [[nodiscard]] static std::vector<ParamDescriptor> makeOutputParams (int outputNumber, int key, int velocity, int channel);
    [[nodiscard]] static bool isOutputPort (const PortDescriptor& port) noexcept
    {
        return port.kind == PortKind::Midi && port.direction == PortDirection::Out;
    }

    const juce::String getName() const override { return "MIDI Splitter"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    // True only so ordering edges can exist.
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
    using Mask = std::uint8_t;   // one bit per output, maxOutputs == 8
    static_assert (maxOutputs <= 8, "Mask holds one bit per output");

    [[nodiscard]] Mask allOutputsMask (int count) const noexcept;
    [[nodiscard]] Mask splitMask (int value, const std::array<std::atomic<int>, maxOutputs>& splits, int count) const noexcept;
    [[nodiscard]] Mask channelMask (int channel, int count) const noexcept;
    void emit (Mask mask, const juce::MidiMessage& msg, int samplePosition) noexcept;

    std::shared_ptr<MidiSplitterOutputs> outputs;

    std::atomic<int> mode { (int) Mode::Key };
    std::atomic<int> outputCount { minOutputs };
    std::array<std::atomic<int>, maxOutputs> keySplits {};
    std::array<std::atomic<int>, maxOutputs> velocitySplits {};
    std::array<std::atomic<int>, maxOutputs> channels {};

    // Audio thread only.
    std::array<std::array<Mask, 128>, 16> owners {};
    int roundRobinNext = 0;
    int lastOutputCount = minOutputs;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSplitterProcessor)
};

// One per MIDI Out port, emitting its buffer.
class MidiSplitterOutputProcessor final : public juce::AudioProcessor
{
public:
    MidiSplitterOutputProcessor (std::shared_ptr<MidiSplitterOutputs> sharedOutputs, int outputIndex);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "MIDI Splitter (output)"; }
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
    std::shared_ptr<MidiSplitterOutputs> outputs;
    int index;
    std::uint64_t lastSerial = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSplitterOutputProcessor)
};

} // namespace loom
