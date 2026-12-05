#pragma once

#include "ArrangementLane.h"
#include "MidiStateTracker.h"
#include "SwitchChangeReporter.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SwitchSequence.h"
#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace loom
{

/**
    MIDI source switcher, NodeKind::MidiSwitch.
    One MIDI pin per node forces several graph nodes.
    All share one MidiSwitchState.
*/

// One input's per-block MIDI slot, written every block.
// Uses the triple-buffer exchange protocol, never round-robin.
// Rapid publishes make round-robin unsafe.
struct MidiSwitchInputSlot
{
    // Fixed POD array: copyable, no allocation.
    //
    // DESIGN NOTE: events are raw messages, keeping channel,
    // CCs, bend and pedals. SysEx doesn't fit.
    struct Event
    {
        int sampleOffset = 0;
        std::array<juce::uint8, 3> bytes {};
        juce::uint8 size = 0;

        Event() = default;

        // Note shorthand, for tests.
        Event (int offset, bool on, int pitch, float velocity, int channel = 1) noexcept
            : sampleOffset (offset), size (3)
        {
            const auto ch = (juce::uint8) (juce::jlimit (1, 16, channel) - 1);
            bytes[0] = (juce::uint8) ((on ? 0x90 : 0x80) | ch);
            bytes[1] = (juce::uint8) juce::jlimit (0, 127, pitch);
            bytes[2] = on ? (juce::uint8) juce::jlimit (1, 127, (int) std::lround (velocity * 127.0f)) : (juce::uint8) 0;
        }

        // False for messages over 3 bytes.
        bool assign (int offset, const juce::uint8* data, int numBytes) noexcept
        {
            if (numBytes < 1 || numBytes > 3)
                return false;
            sampleOffset = offset;
            size = (juce::uint8) numBytes;
            bytes = {};
            for (int i = 0; i < numBytes; ++i)
                bytes[(size_t) i] = data[i];
            return true;
        }

        [[nodiscard]] int status() const noexcept { return bytes[0] & 0xF0; }
        [[nodiscard]] bool isChannelMessage() const noexcept { return bytes[0] >= 0x80 && bytes[0] < 0xF0; }
        [[nodiscard]] int channelIndex() const noexcept { return bytes[0] & 0x0F; }
        [[nodiscard]] bool isNoteOn() const noexcept { return size == 3 && status() == 0x90 && bytes[2] != 0; }
        [[nodiscard]] bool isNoteOff() const noexcept
        {
            return size == 3 && (status() == 0x80 || (status() == 0x90 && bytes[2] == 0));
        }
        [[nodiscard]] bool isController() const noexcept { return size == 3 && status() == 0xB0; }
        [[nodiscard]] bool isPitchWheel() const noexcept { return size == 3 && status() == 0xE0; }
        [[nodiscard]] bool isAllNotesOff() const noexcept
        {
            return isController() && (bytes[1] == 123 || bytes[1] == 120);
        }
        [[nodiscard]] int pitch() const noexcept { return bytes[1] & 0x7F; }
        [[nodiscard]] float velocity() const noexcept { return (float) bytes[2] / 127.0f; }
    };

    // On overflow, CCs drop before Note Offs.
    static constexpr int maxEvents = 256;
    static constexpr int reservedForNoteOffs = 32;
    std::array<Event, maxEvents> events {};
    int count = 0;
    int numSamples = 0;   // the block length this slot was captured against

    // The reserved tail takes only Note Offs.
    void push (int offset, const juce::uint8* data, int numBytes) noexcept
    {
        if (count >= maxEvents)
            return;

        Event e;
        if (! e.assign (offset, data, numBytes))
            return;

        if (count >= maxEvents - reservedForNoteOffs && ! (e.isNoteOff() || e.isAllNotesOff()))
            return;

        events[(size_t) count++] = e;
    }
};

// Both sides are audio-thread callbacks of sibling nodes.
// JUCE orders neither, so use the full exchange.

// Per-input exchange triple buffer, as in ModulationRouter.
class MidiSwitchInputExchange
{
public:
    // Input processor only. As ModulationRouter::publish().
    void publish (const MidiSwitchInputSlot& next) noexcept
    {
        beginPublish() = next;
        commitPublish();
    }

    // Fill in place, then commitPublish(). Saves copies.
    [[nodiscard]] MidiSwitchInputSlot& beginPublish() noexcept
    {
        auto& slot = slots[(size_t) writeSlot];
        slot.count = 0;
        slot.numSamples = 0;
        return slot;
    }

    void commitPublish() noexcept
    {
        const auto newState = (uint8_t) ((writeSlot << indexShift) | dirtyBit);
        const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
        writeSlot = oldState >> indexShift;
    }

    // Output processor only. As ModulationRouter::deliverBlock().
    [[nodiscard]] const MidiSwitchInputSlot& read() noexcept
    {
        if ((spareSlotState.load (std::memory_order_acquire) & dirtyBit) != 0)
        {
            const auto newState = (uint8_t) (readSlot << indexShift);
            const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
            readSlot = oldState >> indexShift;
        }

        return slots[(size_t) readSlot];
    }

    // Call after read(). A skipped publisher block
    // would otherwise replay note-ons, advancing twice.
    void consume() noexcept { slots[(size_t) readSlot].count = 0; }

private:
    std::array<MidiSwitchInputSlot, 3> slots;

    static constexpr uint8_t dirtyBit = 0b001;
    static constexpr int indexShift = 1;
    std::atomic<uint8_t> spareSlotState { 0u };

    int writeSlot = 1;
    int readSlot = 2;
};

// Mode, grid, steps, weights and queue.
// A TripleBuffer hands them over.
struct MidiSwitchScheduleSnapshot
{
    static constexpr int maxRotationSteps = 32;
    static constexpr int maxInputs = 8;   // matches MidiSwitchProcessor::maxInputs

    MidiSwitchMode mode = MidiSwitchMode::Manual;
    double gridLengthBeats = 4.0;   // resolved on the message thread

    struct RotationStep { PortId inputPort = 0; double lengthBeats = 4.0; };
    std::array<RotationStep, maxRotationSteps> rotation {};
    int rotationCount = 0;

    struct InputWeight { PortId inputPort = 0; float weight = 1.0f; };
    std::array<InputWeight, maxInputs> weights {};
    int weightCount = 0;

    // Declared inputs in order: audio can't read descriptors.
    std::array<PortId, maxInputs> inputPorts {};
    int inputPortCount = 0;
};

// State shared by the switch's graph nodes.
struct MidiSwitchState
{
    static constexpr int maxInputs = MidiSwitchScheduleSnapshot::maxInputs;

    // removeMidiSwitchInput's floor.
    static constexpr int minInputs = 1;

    // Indexed by `inputPort - 1`. Preallocated.
    std::array<MidiSwitchInputExchange, maxInputs> inputSlots;

    // Trigger In's own capture slot.
    MidiSwitchInputExchange triggerSlot;

    // Message writes, audio reads.
    TripleBuffer<MidiSwitchScheduleSnapshot> schedules;
    MidiSwitchScheduleSnapshot lastSchedule;   // message-thread only

    // Message queues, audio consumes. 0 = nothing queued.
    std::atomic<uint32_t> manualQueue { 0 };

    // Flattened lane, disabled by default.
    ArrangementLaneExchange arrangementLane;

    // Message-thread publish.
    void publishSchedule (const MidiSwitchScheduleSnapshot& next) noexcept
    {
        lastSchedule = next;
        schedules.writeBuffer() = next;
        schedules.publish();
    }
};

// Captures its block's MIDI into the shared slot.
class MidiSwitchInputProcessor final : public juce::AudioProcessor
{
public:
    // `triggerCapture` publishes into triggerSlot instead.
    // `inputSlotIndex` is then -1.
    MidiSwitchInputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int inputSlotIndex,
                              bool triggerCapture = false);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "MidiSwitch (input)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }

    // True only so the ordering connection can exist.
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
    std::shared_ptr<MidiSwitchState> state;
    int slotIndex;       // `port - 1`.
    bool triggerCapture; // true: publish to triggerSlot.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSwitchInputProcessor)
};

// The switch logic, at the node's graph id.
// Releases the outgoing input at switch points.
class MidiSwitchOutputProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t modeParamId = 1;

    // The raw value IS the grid in beats, assuming 4/4.
    static constexpr uint32_t gridDivisionParamId = 2;

    // Fixed "Trigger In" port id, outside 1..maxInputs.
    // isSwitchableMidiSwitchInputPort() is the one exclusion.
    static constexpr PortId triggerInPortId = 9;

    MidiSwitchOutputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int maxInputCount);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. Inputs in declaration order.
    void setSwitchState (MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                         const std::vector<MidiSwitchRotationStep>& rotation,
                         const std::vector<MidiSwitchInputWeight>& weights,
                         const std::vector<PortId>& inputPorts);

    // Message thread.
    void queueInput (PortId inputPort) noexcept;

    // Message thread. Picked up next block.
    void setArrangementLane (const ArrangementLaneSnapshot& lane) noexcept { state->arrangementLane.publish (lane); }

    // Reports input changes while a switch take records.
    [[nodiscard]] SwitchChangeReporter& getChangeReporter() noexcept { return changeReporter; }

    // Message thread, on every edge teardown.
    // A lost source can't send Note Off.
    // So force-release the active input.
    void notifyInputDisconnected (PortId inputPort) noexcept;

    // Message thread, for building grown inputs.
    [[nodiscard]] std::shared_ptr<MidiSwitchState> getSharedState() const noexcept { return state; }

    // Polled atomics. Callers re-resolve the processor by NodeId.
    [[nodiscard]] PortId getActiveInput() const noexcept
    {
        return activeInput.load (std::memory_order_relaxed);
    }
    [[nodiscard]] PortId getPendingInput() const noexcept
    {
        return pendingInput.load (std::memory_order_relaxed);
    }
    // Sequence mode: a manual pick overrides it.
    [[nodiscard]] bool isSequenceLive() const noexcept
    {
        return sequenceLiveFlag.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return "MidiSwitch"; }
    double getTailLengthSeconds() const override { return 0.0; }

    // Declared only so ordering edges can connect.
    // Without them, input capture could render later.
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
    std::shared_ptr<MidiSwitchState> state;
    int maxInputs;

    // Audio only. Forces re-validating the active input.
    bool scheduleResetPending = true;

    // Audio only. State held downstream, released on switch.
    MidiStateTracker sounding;

    // Audio only. This block's switches, in sample order.
    struct SwitchPoint
    {
        int sampleOffset = 0;
        PortId input = 0;   // 0 = Off
    };
    static constexpr int maxSwitchPointsPerBlock = 128;
    std::array<SwitchPoint, maxSwitchPointsPerBlock> switchPoints {};
    int switchPointCount = 0;
    PortId blockStartInput = 0;

    void noteSwitchPoint (int sampleOffset, PortId input) noexcept;
    void releaseSounding (int sampleOffset, juce::MidiBuffer& midiOut) noexcept;
    void copyActiveInputEvents (int numSamples, juce::MidiBuffer& midiOut) noexcept;

    double currentSampleRate = 44100.0;

    // Audio only. Sequence needs no step pointer.
    PortId currentActiveInput = 0;
    int triggerStepIndex = -1;

    // Audio only. Sequence's live override and last mode.
    bool sequenceLive = false;
    MidiSwitchMode lastSeenMode = MidiSwitchMode::Manual;
    std::atomic<bool> sequenceLiveFlag { false };

    // Audio only. Armed step, -1 none.
    // Note Ons before the boundary compound.
    int triggerArmedStepIndex = -1;

    juce::Random random;

    // Audio only. Detects the play to stop edge.
    bool wasPlayingLastBlock = false;

    // Message-readable publish targets.
    std::atomic<PortId> activeInput { 0 };
    std::atomic<PortId> pendingInput { 0 };

    // Message writes, audio reads.
    std::atomic<bool> pendingForceRelease { false };

    // Audio only. Manual queue, then Random, else keep.
    // Returns 0 only without inputs.
    [[nodiscard]] PortId resolveNextInput (const MidiSwitchScheduleSnapshot& schedule) noexcept;

    // Step at `ppq` and its end. Empty list
    // gives each input one Quantize length.
    [[nodiscard]] PortId sequenceInputAt (const MidiSwitchScheduleSnapshot& schedule, double ppq,
                                          double* stepEndBeat = nullptr) const noexcept;

    // Records a switch point. No-op for 0 or active.
    // May run several times per block.
    void switchActiveInput (PortId nextActiveInput, int sampleOffset, juce::MidiBuffer& midiOut) noexcept;

    // --- arrangement lane, audio thread only ---
    ArrangementLaneFollower laneFollower;
    PlayheadJumpDetector jumpDetector;
    SwitchChangeReporter changeReporter;

    // Restored when leaving Off in Manual or Random.
    PortId lastNonOffInput = 0;

    // Audio only. A Stop pick landed.
    // Survives prepareToPlay and transport Stop.
    bool stoppedByUser = false;

    // Releases everything at `sampleOffset`.
    void switchToOff (int sampleOffset, juce::MidiBuffer& midiOut) noexcept;

    // Resets scheduling, then picks per mode.
    void restartForAutoSegment (const MidiSwitchScheduleSnapshot& schedule, int sampleOffset, double segmentStartPpq,
                                juce::MidiBuffer& midiOut) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSwitchOutputProcessor)
};

// False for "Trigger In", which is never passed through.
// Every input-port scan must use this.
[[nodiscard]] inline bool isSwitchableMidiSwitchInputPort (const PortDescriptor& port) noexcept
{
    return port.kind == PortKind::Midi && port.direction == PortDirection::In
        && port.id != MidiSwitchOutputProcessor::triggerInPortId;
}

// Grid as a fraction of a beat.
// The only conversion, so all callers agree.
// The param is beats in sixteenths, so denominator is 4.
// Defaults to {1, 4}.
[[nodiscard]] inline std::pair<int, int> midiSwitchGridFractionFromParams (const std::vector<ParamDescriptor>& params) noexcept
{
    for (const auto& param : params)
    {
        if (param.id == MidiSwitchOutputProcessor::gridDivisionParamId)
            return { juce::jmax (1, static_cast<int> (std::lround (param.defaultValue * 4.0f))), 4 };
    }

    return { 1, 4 };
}

} // namespace loom
