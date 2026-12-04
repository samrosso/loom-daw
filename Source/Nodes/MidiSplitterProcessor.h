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
    NodeKind::MidiSplitter: one MIDI In, 2..8 MIDI Outs. Each Note On goes to
    the one output its Mode picks; its Note Off follows it there.

    Modes (stepped Mode param):
      - Key: output i takes notes from its Key split up to the next output's.
        Out 1 always starts at 0, so its own Key param is unused.
      - Velocity: the same split on Note On velocity.
      - Channel: each output names a channel 1..16, or Rest (0). A message
        goes to every output naming its channel, else to every Rest output.
      - Round Robin: Note Ons cycle through the outputs in order. A pitch
        still held when it is played again keeps its output.

    Splits are read as "the last output whose split is at or below the
    value", so crossed splits still route every note somewhere.

    Non-note messages: in Channel mode they route by channel like notes. In
    every other mode they go to all outputs, so sustain and pitch bend reach
    every split. Poly aftertouch follows its note's output. Messages with no
    channel (SysEx, clock) go to all outputs in every mode.

    Note Off routing: an owner table (channel x pitch -> output bitmask)
    records where each Note On went, so a Note Off reaches the same output
    even if a split, channel or the Mode moved while the note was held. In
    Key, Velocity and Channel modes a pitch retriggered before its Note Off
    may OR a second output in; its first Note Off then releases both. A
    Note Off with no recorded owner goes to every output a Note On could
    reach (the channel's outputs in Channel mode, else all), which is
    harmless.

    DESIGN NOTE, why several graph nodes: AudioProcessorGraph gives each node
    ONE MIDI output pin, so distinguishable outputs need one graph node each.
    The routing runs here, at the node's ordinary graph id, and fills one
    MidiBuffer per output in MidiSplitterOutputs. Each MIDI Out port is a
    hidden MidiSplitterOutputProcessor at GraphModel::
    toMidiSplitterOutputGraphNodeId, which copies its buffer out. It is the
    mirror image of MidiSwitch's hidden inputs.

    DESIGN NOTE, why no triple buffer (unlike MidiSwitchInputExchange): an
    eventless MIDI connection from this node into every output node orders
    them within a pass, and a pass finishes every node before the next one
    starts. So writer and readers never overlap, and the renderer's own
    dependency hand-off orders the memory. `blockSerial` exists for the one
    case where this node does not run: freeze suspends it while the hidden
    outputs keep running. An output that sees no new serial emits nothing
    rather than replaying the last block.

    Output count changes come from GraphModel (setOutputCount). Removing an
    output renumbers the ones after it, so the owner table is cleared on any
    shrink. GraphModel unwires every output edge then, which releases what
    each one held at its receiver (MidiReleaseProcessor), and rewires the
    survivors, so nothing is left hanging downstream.
*/
struct MidiSplitterOutputs
{
    static constexpr int maxOutputs = 8;

    MidiSplitterOutputs();

    // Written by MidiSplitterProcessor::processBlock, read by each
    // MidiSplitterOutputProcessor later in the same pass. Sized up front so
    // the audio thread never grows them in the common case.
    std::array<juce::MidiBuffer, maxOutputs> buffers;

    // Bumped once per routed block, after every buffer is filled.
    std::atomic<std::uint64_t> blockSerial { 0 };
};

class MidiSplitterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class Mode { Key = 0, Velocity = 1, Channel = 2, RoundRobin = 3 };

    static constexpr int minOutputs = 2;
    static constexpr int maxOutputs = MidiSplitterOutputs::maxOutputs;

    // Ports: MIDI Out N is port N (1..maxOutputs), positional and dense.
    // GraphModel::removeMidiSplitterOutput renumbers survivors. MIDI In
    // sits outside that range.
    static constexpr std::uint32_t midiInPortId = 9;

    // Params. Out N's three params are base + N, renumbered together with
    // the port.
    static constexpr std::uint32_t modeParamId = 1;
    static constexpr std::uint32_t keyParamBase = 100;
    static constexpr std::uint32_t velocityParamBase = 200;
    static constexpr std::uint32_t channelParamBase = 300;

    static constexpr int restChannel = 0;   // Channel value meaning "anything no other output takes"

    MidiSplitterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (std::uint32_t paramId, float value) override;

    // Message thread (GraphModel). Clamped to [minOutputs, maxOutputs].
    void setOutputCount (int count) noexcept;
    [[nodiscard]] int getOutputCount() const noexcept { return outputCount.load (std::memory_order_relaxed); }

    [[nodiscard]] std::shared_ptr<MidiSplitterOutputs> getOutputs() const noexcept { return outputs; }

    // Out N's param kind and 0-based output index from a param id, or
    // nullopt for Mode or an id out of range.
    enum class OutputParam { Key, Velocity, Channel };
    struct DecodedParam { OutputParam param; int index; };
    [[nodiscard]] static std::optional<DecodedParam> decodeOutputParam (std::uint32_t paramId) noexcept;

    // Descriptor pieces for Out N (1-based), shared by MidiSplitterTraits'
    // build and GraphModel's add/remove so names and ranges cannot drift.
    [[nodiscard]] static PortDescriptor makeOutputPort (int outputNumber);
    [[nodiscard]] static std::vector<ParamDescriptor> makeOutputParams (int outputNumber, int key, int velocity, int channel);
    [[nodiscard]] static bool isOutputPort (const PortDescriptor& port) noexcept
    {
        return port.kind == PortKind::Midi && port.direction == PortDirection::Out;
    }

    const juce::String getName() const override { return "MIDI Splitter"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    // Never emits on its own pin: its payload travels through
    // MidiSplitterOutputs. True so the ordering connection into each
    // hidden output can exist.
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

// One per MIDI Out port, at GraphModel::toMidiSplitterOutputGraphNodeId.
// Replaces whatever reached its pin (only the eventless ordering
// connection) with its output's buffer for this pass.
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
