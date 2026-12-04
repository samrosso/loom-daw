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
    A MIDI source switcher, backing NodeKind::MidiSwitch — several self-
    growing Midi-In ports, one Midi-Out port, passing through only whichever
    one input is currently "active," switched on a musical grid boundary.
    See GraphTypes.h's NodeKind::MidiSwitch comment and the plan this was
    built from for the full product shape (Manual/Sequence/Random/Trigger modes,
    always-available manual click-to-queue).

    AudioProcessorGraph gives every graph node exactly one MIDI pin
    (GraphModel::wireLiveConnection's own comment) — nothing before this
    node ever needed two *simultaneous, distinguishable* live MIDI inputs on
    one logical node. Resolved the same way FeedbackDelayProcessor.h already
    resolved an analogous one-node-can't-do-this problem: one logical
    NodeKind, backed by several real AudioProcessorGraph nodes sharing state
    via std::shared_ptr, with no live graph-level connection between them in
    the direction that would matter.

    - MidiSwitchInputProcessor: one instance per declared Midi-In port, each
      at its own reserved graph node id (GraphModel::
      toMidiSwitchInputGraphNodeId), so each input owns its own
      midiChannelIndex pin and its events never merge with another input's.
      Does nothing but copy this block's incoming MidiBuffer into its own
      slot on the shared MidiSwitchState.
    - MidiSwitchOutputProcessor: the real logic, at the node's ordinary graph
      id. Reads transport position, detects grid-boundary crossings,
      resolves which input is active, force-emits note-offs for the
      outgoing input's still-sounding notes, and copies the active input's
      buffered MIDI into the node's real MIDI-Out buffer. See its own class
      comment below for the scheduling algorithm, modeled directly on
      PianoRollProcessor/SequencerProcessor's own two-window loop-boundary
      handling.

    Both processor kinds share one std::shared_ptr<MidiSwitchState> — same
    shape FeedbackDelayState is shared between FeedbackDelayTapProcessor/
    FeedbackDelayCaptureProcessor.
*/

// One input's lock-free per-block MIDI capture slot. Written every audio
// block (unlike PianoRollProcessor/SequencerProcessor's pattern hand-off,
// which is written only on rare UI edits), so this uses the same lock-free
// triple-buffer *exchange* protocol ModulationRouter.h documents as the
// crash-tested-correct scheme — NOT PianoRollProcessor's older round-robin
// triple buffer, which ModulationRouter's own class comment documents as
// unsafe under rapid concurrent publish. Here the "rapid concurrent
// publish" hazard is real: every MidiSwitchInputProcessor writes its own
// slot once per block, at audio rate, potentially many times before
// MidiSwitchOutputProcessor's own processBlock call (elsewhere in the same
// graph traversal) gets around to reading it.
struct MidiSwitchInputSlot
{
    // Bounded, matching MidiBuffer's own "no allocation once capacity
    // stabilises" contract PianoRollProcessor.h documents — a fixed-size
    // POD array instead of a real juce::MidiBuffer, since this needs to be
    // trivially copyable into a plain triple-buffer slot with no
    // allocation on either side.
    //
    // DESIGN NOTE, MIDI routing pass: an event is the raw message (up to
    // three bytes), not a pre-digested note. The old {noteOn, pitch,
    // velocity} shape dropped the channel and every non-note message, so a
    // MIDI Clips node turned a multi-channel source into channel 1 and ate
    // its CCs, pitch bend, aftertouch and sustain pedal. SysEx (longer than
    // three bytes) still does not fit and is not carried.
    struct Event
    {
        int sampleOffset = 0;
        std::array<juce::uint8, 3> bytes {};
        juce::uint8 size = 0;

        Event() = default;

        // Note On / Note Off shorthand, for tests and hand-built slots.
        Event (int offset, bool on, int pitch, float velocity, int channel = 1) noexcept
            : sampleOffset (offset), size (3)
        {
            const auto ch = (juce::uint8) (juce::jlimit (1, 16, channel) - 1);
            bytes[0] = (juce::uint8) ((on ? 0x90 : 0x80) | ch);
            bytes[1] = (juce::uint8) juce::jlimit (0, 127, pitch);
            bytes[2] = on ? (juce::uint8) juce::jlimit (1, 127, (int) std::lround (velocity * 127.0f)) : (juce::uint8) 0;
        }

        // A raw channel or system message of 1 to 3 bytes. False (and the
        // event untouched) for anything longer.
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

    // Room for a dense block (a chord, its pedal and a stream of CCs or
    // bend). Past it, Note Offs still get in (see push()), so a burst can
    // drop a CC but never leave a note hanging.
    static constexpr int maxEvents = 256;
    static constexpr int reservedForNoteOffs = 32;
    std::array<Event, maxEvents> events {};
    int count = 0;
    int numSamples = 0;   // the block length this slot was captured against

    // Appends one raw message. The last reservedForNoteOffs entries only
    // take Note Offs and All Notes Off, so an overflow loses something
    // harmless first.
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

// One publisher (MidiSwitchInputProcessor::processBlock, audio thread), one
// consumer (MidiSwitchOutputProcessor::processBlock, also audio thread, but
// a DIFFERENT node's callback within the same graph traversal — JUCE gives
// no ordering guarantee between sibling nodes with no direct graph
// connection between them, so this needs the same cross-callback safety a
// message-thread/audio-thread handoff would, not just a same-thread
// reordering guard). See MidiSwitchInputExchange below for the actual
// triple-buffer implementing that.

// Per-input lock-free triple buffer, exchange protocol — see
// MidiSwitchInputSlot's own comment for why this can't reuse
// PianoRollProcessor's simpler round-robin scheme. Mirrors ModulationRouter's
// three-slots-plus-packed-spare-state shape exactly, just carrying a
// MidiSwitchInputSlot payload instead of a ModulationSnapshot.
class MidiSwitchInputExchange
{
public:
    // Audio-thread only (MidiSwitchInputProcessor::processBlock). Same
    // protocol as ModulationRouter::publish() — see that method's own
    // comment for the exact handoff mechanism.
    void publish (const MidiSwitchInputSlot& next) noexcept
    {
        beginPublish() = next;
        commitPublish();
    }

    // In-place form of publish(): fill the returned (emptied) slot, then
    // commitPublish(). Saves copying the whole fixed-size event array
    // twice per block when only a few events are used.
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

    // Audio-thread only (MidiSwitchOutputProcessor::processBlock, a
    // different node's callback — see MidiSwitchInputSlot's own comment for
    // why this still needs the full exchange protocol rather than a plain
    // same-thread read). Same protocol as ModulationRouter::deliverBlock().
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

    // Audio-thread only, called by MidiSwitchOutputProcessor::processBlock
    // after it has finished reading the slot returned by read(). Clearing the
    // just-read slot's event count makes the trigger slot idempotent: if the
    // publisher's own processBlock is ever skipped for a block (so no fresh
    // empty slot is published), the very next read() returns this same,
    // already-consumed slot with count == 0 instead of replaying last block's
    // note-ons — the exact double-advance "one Note On moved two steps" bug
    // this guards against. In the normal publish-every-block path this is a
    // no-op, because read() swaps to the freshly published slot before
    // consume() runs.
    void consume() noexcept { slots[(size_t) readSlot].count = 0; }

private:
    std::array<MidiSwitchInputSlot, 3> slots;

    static constexpr uint8_t dirtyBit = 0b001;
    static constexpr int indexShift = 1;
    std::atomic<uint8_t> spareSlotState { 0u };

    int writeSlot = 1;
    int readSlot = 2;
};

// The scheduling/mode half of MidiSwitchState — mode, grid division,
// rotation steps, weights, active/queued input. Message-thread
// setSwitchState() publishes a whole new snapshot through a TripleBuffer
// (the same exchange scheme as the per-input capture above, packaged as a
// class), and audio-thread MidiSwitchOutputProcessor::processBlock claims
// the latest one each block. It replaced a round-robin of three slots and
// one published index, which a fast burst of edits could lap mid-read.
struct MidiSwitchScheduleSnapshot
{
    static constexpr int maxRotationSteps = 32;
    static constexpr int maxInputs = 8;   // matches MidiSwitchProcessor::maxInputs

    MidiSwitchMode mode = MidiSwitchMode::Manual;
    double gridLengthBeats = 4.0;   // bars * beatsPerBar, resolved message-thread-side

    struct RotationStep { PortId inputPort = 0; double lengthBeats = 4.0; };
    std::array<RotationStep, maxRotationSteps> rotation {};
    int rotationCount = 0;

    struct InputWeight { PortId inputPort = 0; float weight = 1.0f; };
    std::array<InputWeight, maxInputs> weights {};
    int weightCount = 0;

    // The full set of currently-declared Midi-In ports, in declaration
    // order — needed by the audio thread to know which input ids actually
    // exist right now (e.g. for Manual mode's "just keep whatever's active"
    // fallback when nothing else picks a target) without reaching into
    // NodeDescriptor, which is message-thread-only.
    std::array<PortId, maxInputs> inputPorts {};
    int inputPortCount = 0;
};

// MidiSwitch: the full shared state two-plus real graph nodes coordinate
// through — see this file's own class comment. Held by
// std::shared_ptr<MidiSwitchState>, same lifetime shape FeedbackDelayState
// uses.
struct MidiSwitchState
{
    static constexpr int maxInputs = MidiSwitchScheduleSnapshot::maxInputs;

    // Explicit +/- input buttons pass: the floor GraphModel::
    // removeMidiSwitchInput refuses to go below. One, not the starting
    // count of two: a single input still makes sense now that the node is
    // a clip launcher with a Stop pick (switchStopPortId).
    static constexpr int minInputs = 1;

    // One MidiSwitchInputExchange per possible input slot, indexed by
    // (inputPort - 1) — inputPort ids are minted 1..maxInputs in port-
    // declaration order (see GraphModel::maybeGrowMidiSwitchInput), so this
    // never needs a real map. Fixed-capacity, all default-constructed up
    // front — no allocation once the node exists, matching every other
    // fixed-capacity precedent in this codebase (§2.3).
    std::array<MidiSwitchInputExchange, maxInputs> inputSlots;

    // Trigger mode's own capture slot — the dedicated "Trigger In" port
    // (MidiSwitchOutputProcessor::triggerInPortId) is not one of the
    // numbered switchable inputs above, so it gets its own exchange rather
    // than a slot in inputSlots. Written by its own MidiSwitchInputProcessor
    // instance (constructed with triggerCapture=true), read once per block
    // by MidiSwitchOutputProcessor::processBlock's Trigger-mode branch.
    MidiSwitchInputExchange triggerSlot;

    // Message-thread write / audio-thread read, the same TripleBuffer
    // PianoRollProcessor's pattern uses. `lastSchedule` is the writer's own
    // copy of the newest snapshot, for setParamValue's one-field edits.
    TripleBuffer<MidiSwitchScheduleSnapshot> schedules;
    MidiSwitchScheduleSnapshot lastSchedule;   // message-thread only

    // Manual queue: settable from the message thread (GraphModel::
    // queueMidiSwitchInput), consumed (read-then-cleared) by the audio
    // thread's own grid-crossing check. 0 (invalid PortId, see
    // GraphTypes.h's own "no port" convention used elsewhere — PortId 0
    // never occurs, since every real port id starts at 1) means "nothing
    // queued." Plain atomic<uint32_t>, no allocation/lock either side.
    std::atomic<uint32_t> manualQueue { 0 };

    // Arrangement panel: this node's flattened lane, published by
    // ProjectController::publishArrangementLanes through
    // MidiSwitchOutputProcessor::setArrangementLane. Disabled by default,
    // which leaves the node behaving exactly as before the arrangement.
    ArrangementLaneExchange arrangementLane;

    // Message-thread-write / audio-thread-read publish, matching
    // setSwitchState()'s TripleBuffer contract above.
    void publishSchedule (const MidiSwitchScheduleSnapshot& next) noexcept
    {
        lastSchedule = next;
        schedules.writeBuffer() = next;
        schedules.publish();
    }
};

// Trivial: no audio buses, isMidiEffect()-shaped like SequencerProcessor
// (acceptsMidi() == true, producesMidi() == false — it never sends MIDI
// itself, only captures it for the output processor to read). Its whole job
// is copying this block's incoming MidiBuffer into its own slot on the
// shared state.
class MidiSwitchInputProcessor final : public juce::AudioProcessor
{
public:
    // `triggerCapture` = true makes this instance publish into the shared
    // state's dedicated triggerSlot instead of inputSlots[inputSlotIndex] —
    // `inputSlotIndex` is unused (pass -1) in that case. Defaulted false so
    // every pre-existing call site (a real numbered input) is unaffected.
    MidiSwitchInputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int inputSlotIndex,
                              bool triggerCapture = false);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "MidiSwitch (input)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }

    // Never actually sends anything through its own midiChannelIndex output
    // (the real payload only ever travels through the shared MidiSwitchState
    // slot) — true here purely so GraphModel::addLiveMidiSwitchNode can wire
    // an eventless ordering connection from this node into
    // MidiSwitchOutputProcessor, forcing this processor to always run first
    // within a block — see that class's own acceptsMidi() comment for why.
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
    int slotIndex;       // index into state->inputSlots, (inputPort - 1) — unused if triggerCapture
    bool triggerCapture; // true => publish into state->triggerSlot instead

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSwitchInputProcessor)
};

// The real logic, one no-audio-buses isMidiEffect() processor at the node's
// ordinary graph id:
//   1. Reads transport position exactly like PianoRollProcessor::
//      processBlock's opening lines — bails silently if no position/bpm
//      available.
//   2. Converts the published schedule's gridLengthBeats (already resolved
//      message-thread-side from the grid-division param) into this block's
//      beat window, detecting a grid-boundary crossing using the exact
//      two-window-split technique PianoRollProcessor/SequencerProcessor
//      already use for pattern-loop wraparound — the mechanism is
//      identical, just "boundary every gridLengthBeats" instead of "loop
//      every lengthBeats."
//   3. On a crossing: resolves the next active input (manual queue first
//      if pending, else Sequence's step at the song position, else
//      Random's weighted pick via juce::Random seeded once at
//      construction — RT-safe, no allocation).
//   4. On any switch: records a switch point at the exact sample offset.
//   5. Copies the slot MIDI for this block into the real output MidiBuffer,
//      each event taken from the input active at its own sample, every
//      message kind and channel kept. At each switch point the outgoing
//      input's notes, pedals and bend are released (releaseSounding).
//   6. Publishes the resolved active/pending input back into plain atomics
//      (like LfoProcessor::getCurrentPhase()) for UI polling.
class MidiSwitchOutputProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t modeParamId = 1;

    // gridDivisionParamId's raw value IS the grid length directly, in
    // beats (continuous, not a stepped index into a fixed table — a
    // 3-segment Bars.Beat.16th picker on the UI side, see
    // MidiSwitchNode.tsx's own Grid control) — assumes 4/4, matching every
    // other node here.
    static constexpr uint32_t gridDivisionParamId = 2;

    // The fixed, non-removable "Trigger In" port id — Trigger mode's own
    // external advance signal, not one of the growable numbered "MIDI In N"
    // switchable inputs (those live at ids [1, MidiSwitchState::maxInputs]).
    // Deliberately outside that range (and its low nibble distinct from
    // every real input's, 1-8) so GraphModel::toMidiSwitchInputGraphNodeId's
    // existing id-packing scheme can be reused verbatim for the trigger
    // capture node with no changes. isSwitchableMidiSwitchInputPort() (this
    // file, below) is the one place that excludes it from every "scan this
    // node's Midi-In ports" loop — use that rather than re-deriving the
    // exclusion at each call site.
    static constexpr PortId triggerInPortId = 9;

    MidiSwitchOutputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int maxInputCount);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread only — mirrors GraphModel::setSequencerPattern's own
    // "update the descriptor, then push into the live processor" shape.
    // `inputPorts` is every currently-declared Midi-In port id, in
    // declaration order (see MidiSwitchScheduleSnapshot::inputPorts' own
    // comment).
    void setSwitchState (MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                         const std::vector<MidiSwitchRotationStep>& rotation,
                         const std::vector<MidiSwitchInputWeight>& weights,
                         const std::vector<PortId>& inputPorts);

    // Message-thread only — GraphModel::queueMidiSwitchInput's hand-off.
    void queueInput (PortId inputPort) noexcept;

    // Message-thread only. Arrangement panel: replaces this node's lane
    // snapshot (see ArrangementLane.h). Picked up at the next audio block.
    void setArrangementLane (const ArrangementLaneSnapshot& lane) noexcept { state->arrangementLane.publish (lane); }

    // Automation record: active-input changes while a switch take writes.
    [[nodiscard]] SwitchChangeReporter& getChangeReporter() noexcept { return changeReporter; }

    // Message-thread only — GraphModel::unwireLiveConnection's hand-off
    // when the edge feeding `inputPort` is torn down (disconnect, "-"
    // input removal, or node deletion; every edge-teardown path in
    // GraphModel funnels through that one function). If `inputPort` is
    // currently the active input, its source device is now gone and can
    // never send the matching note-off for whatever it left sounding —
    // requests processBlock's own force-release-everything-sounding pass
    // (the same one switchActiveInput()/the stopped-transport branch
    // already use) on the very next block. Fixes the reported bug where a
    // note stuck on by switching inputs mid-hold stayed stuck even after
    // removing the link, because nothing was watching for the link itself
    // going away — only for the active PORT changing, which a bare
    // disconnect/reconnect on the same port never does.
    void notifyInputDisconnected (PortId inputPort) noexcept;

    // Message-thread only — GraphModel::maybeGrowMidiSwitchInput needs the
    // same shared_ptr this processor already holds to construct a freshly-
    // grown input's own MidiSwitchInputProcessor against, without GraphModel
    // itself having to keep a second, parallel NodeId -> shared_ptr map.
    [[nodiscard]] std::shared_ptr<MidiSwitchState> getSharedState() const noexcept { return state; }

    // Message-thread-safe polls, mirroring LfoProcessor::getCurrentPhase()'s
    // "plain atomic, not a ModulationRouter cell" precedent — see that
    // class's own DESIGN NOTE for why: nothing holds a raw pointer to
    // either cell across a block boundary, ProjectController re-resolves
    // the live processor by NodeId on every poll instead.
    [[nodiscard]] PortId getActiveInput() const noexcept
    {
        return activeInput.load (std::memory_order_relaxed);
    }
    [[nodiscard]] PortId getPendingInput() const noexcept
    {
        return pendingInput.load (std::memory_order_relaxed);
    }
    // Sequence mode: true while a manual pick has the node "live", no longer
    // following its sequence (see GraphTypes.h's MidiSwitchMode comment).
    [[nodiscard]] bool isSequenceLive() const noexcept
    {
        return sequenceLiveFlag.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return "MidiSwitch"; }
    double getTailLengthSeconds() const override { return 0.0; }

    // acceptsMidi() == true here even though this processor never reads its
    // own midiChannelIndex input buffer (every real upstream source resolves
    // onto a hidden MidiSwitchInputProcessor instead — see GraphModel::
    // resolveLiveEndpoint's MidiSwitch branch) — declared solely so
    // GraphModel::addLiveMidiSwitchNode can wire an eventless ordering
    // connection from each input processor into this one, the same
    // "declares a MIDI pin purely to force scheduler order, never actually
    // reads/writes real events on it" trick FeedbackDelayCaptureProcessor
    // already established. Without it, AudioProcessorGraph has no
    // dependency at all between the input processors and this one (state is
    // shared via std::shared_ptr, not graph wiring), so their relative
    // render order within a single block is unspecified — this processor
    // could run before any input processor has published this block's MIDI
    // yet, which is exactly what made runMidiSwitchWiringTest's very first
    // block fail (no note reached the receiver at all, not even one block
    // late).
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

    // Audio-thread only. Set by prepareToPlay. A fresh schedule claimed
    // from the TripleBuffer does the same: both force a full re-resolve of
    // the currently-active input's validity, mirroring PianoRollProcessor's
    // own "pattern changed under me" detection.
    bool scheduleResetPending = true;

    // Audio-thread only: what the active input's stream has left held down
    // at the receiver, per channel. Only one input passes at a time, so a
    // switch releases all of it (releaseSounding): Note Offs for sounding
    // notes, pedal-ups for held Sustain/Sostenuto, and a centred pitch bend
    // for a bent channel, so the next input does not inherit a stuck pedal
    // or a bent pitch it never asked for.
    MidiStateTracker sounding;

    // Audio-thread only: this block's input changes, in sample order. The
    // copy at the end of processBlock routes each event by the input that
    // was active at its own sample, and releases at each switch's sample.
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

    // Audio-thread only: which input is currently active, and scheduling
    // state that must persist across blocks (Random's juce::Random engine,
    // seeded once at construction — RT-safe, no allocation; Trigger's own
    // current step index into the SAME step array Sequence uses). Sequence
    // keeps no step pointer: its step is a function of the song position.
    PortId currentActiveInput = 0;
    int triggerStepIndex = -1;

    // Audio-thread only: Sequence mode's live state (a manual pick landed,
    // the node no longer follows its sequence), and the mode it was last
    // seen in so a mode change can end live. Mirrored to sequenceLiveFlag
    // for the UI.
    bool sequenceLive = false;
    MidiSwitchMode lastSeenMode = MidiSwitchMode::Manual;
    std::atomic<bool> sequenceLiveFlag { false };

    // Audio-thread only: Trigger mode's own "armed" next step - set by a
    // Trigger In Note On but not committed until the next grid boundary,
    // exactly like Manual mode's own click-to-queue landing on the next
    // boundary (see GraphTypes.h's MidiSwitchMode comment). -1 means nothing
    // armed. Several Note Ons before the boundary compound: each arms one
    // further step past whatever's already armed, rather than each
    // recomputing "one past the currently ACTIVE step."
    int triggerArmedStepIndex = -1;

    juce::Random random;

    // Audio-thread only: was the transport playing as of the last block —
    // lets processBlock() detect the exact play->stop transition (not just
    // "currently stopped") so Trigger's own step pointer resets to
    // the sequence's first step exactly once per stop, not on every stopped
    // block thereafter. Reset in prepareToPlay() like every other per-play
    // piece of state here.
    bool wasPlayingLastBlock = false;

    // Message-thread-readable publish targets — see getActiveInput/
    // getPendingInput above.
    std::atomic<PortId> activeInput { 0 };
    std::atomic<PortId> pendingInput { 0 };

    // Message-thread-write (notifyInputDisconnected) / audio-thread-read
    // request flag for the disconnect-triggered force-release above — plain
    // atomic<bool>, same "no allocation/lock either side" shape
    // manualQueue/pendingInput already use for a rare, single-writer signal.
    std::atomic<bool> pendingForceRelease { false };

    // Resolves the next active input at a grid crossing — manual queue
    // first (consumed), else Random's weighted pick, else (Manual mode, or a
    // mode with nothing to resolve) keeps whatever's already active. Never
    // returns 0 unless `inputPorts` is itself empty. Audio-thread only. Not
    // used by Sequence or Trigger mode, which resolve their own next input
    // directly in processBlock().
    [[nodiscard]] PortId resolveNextInput (const MidiSwitchScheduleSnapshot& schedule) noexcept;

    // The Sequence step in effect at `ppq` (SwitchSequence.h), and where it
    // ends. An empty authored list falls back to every declared input for
    // one Quantize length each.
    [[nodiscard]] PortId sequenceInputAt (const MidiSwitchScheduleSnapshot& schedule, double ppq,
                                          double* stepEndBeat = nullptr) const noexcept;

    // Switches the live input to `nextActiveInput` at `sampleOffset` within
    // this block: records a switch point (the copy at the end of the block
    // releases the outgoing input there), then updates
    // currentActiveInput/activeInput. A no-op if
    // `nextActiveInput` is already active or is 0 (nothing to switch to).
    // Shared by the grid-crossing path (Manual/Random, at most one
    // switch per block) and Trigger mode's own per-event loop (which can
    // call this more than once per block, once per Trigger In Note On).
    void switchActiveInput (PortId nextActiveInput, int sampleOffset, juce::MidiBuffer& midiOut) noexcept;

    // --- Arrangement panel, audio thread only ---
    ArrangementLaneFollower laneFollower;
    PlayheadJumpDetector jumpDetector;
    SwitchChangeReporter changeReporter;

    // The input that was active before an Off segment, so leaving Off for
    // an Auto segment in Manual or Random mode has something to keep.
    PortId lastNonOffInput = 0;

    // Audio-thread only. True once a queued Stop pick (switchStopPortId,
    // GraphTypes.h) has landed: the node passes nothing and its Mode logic
    // stays paused until a real input is picked or an arrangement lane
    // segment (Input/Auto) takes over. Deliberately NOT reset by
    // prepareToPlay() or transport Stop/Play: a stopped node stays stopped.
    bool stoppedByUser = false;

    // Off segment: a switch point to "active input 0" at `sampleOffset`,
    // so everything sounding is released there and nothing passes after.
    void switchToOff (int sampleOffset, juce::MidiBuffer& midiOut) noexcept;

    // Entering an Auto segment: reset the scheduler exactly as the Stop path
    // does, then switch to Trigger's step 0 input, Sequence's step at
    // `segmentStartPpq`, or keep the current input for Manual/Random.
    void restartForAutoSegment (const MidiSwitchScheduleSnapshot& schedule, int sampleOffset, double segmentStartPpq,
                                juce::MidiBuffer& midiOut) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiSwitchOutputProcessor)
};

// True for one of a MidiSwitch node's growable, switchable "MIDI In N"
// ports — false for its fixed, non-removable "Trigger In" port (Trigger
// mode's own external advance signal, never itself passed through as a
// source) even though both are PortKind::Midi/PortDirection::In. Every
// place that scans "this node's declared Midi-In ports" — to build the
// schedule's own switchable inputPorts list, or to count/renumber the
// growable inputs — needs this same exclusion, factored out once here so
// GraphModel.cpp's several call sites (and this file's own test helpers)
// can't drift apart on it.
[[nodiscard]] inline bool isSwitchableMidiSwitchInputPort (const PortDescriptor& port) noexcept
{
    return port.kind == PortKind::Midi && port.direction == PortDirection::In
        && port.id != MidiSwitchOutputProcessor::triggerInPortId;
}

// Resolves a MidiSwitch node's current Grid-division param value into the
// numerator/denominator-of-a-beat fraction MidiSwitchOutputProcessor::
// setSwitchState expects (see that method's own comment for the exact
// contract: numerator/denominator directly expresses a fraction of a BEAT,
// e.g. 1/4 = a quarter-beat, 4/1 = one bar at 4/4). The one place this
// conversion happens, so every caller that needs to re-derive "the grid,
// exactly as it currently is" — initial live-node construction
// (GraphModel::addLiveNode), an input add/remove republish (GraphModel::
// republishMidiSwitchSchedule), and a rotation/weights/trigger-steps edit
// that must not silently reset the grid back to some placeholder
// (ProjectController::setMidiSwitchState) — agrees, instead of each
// re-deriving its own (previously inconsistent) conversion.
//
// gridDivisionParamId's own value is already the grid length directly in
// beats (a 3-segment Bars.Beat.16th picker, sixteenth-note granularity —
// see MidiSwitchNode.tsx), so denominator is fixed at 4 (a quarter-beat is
// exactly a sixteenth note) and numerator == round(beats*4), always an
// exact integer at that granularity. Falls back to {1, 4} (a quarter-beat)
// if no Grid param is present at all (e.g. a hand-built test
// NodeDescriptor).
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
