#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "PlayheadJumpDetector.h"
#include "ParameterizedNode.h"
#include "../Graph/AutomationCurve.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

struct SourceValueBlock;   // ModulationRouter.h

/**
    M10: a looping MIDI pattern source, backing NodeKind::PianoRoll. No audio
    buses at all (a pure MIDI generator, matching how JUCE itself expects a
    MIDI-effect processor to be built — see isMidiEffect() below); its one
    output is the MidiBuffer processBlock() fills in, wired downstream to a
    hosted instrument's MIDI-in port by GraphModel's real MIDI edge routing
    (see GraphModel::wireLiveConnection).

    Reads position from AudioProcessor::getPlayHead() — GraphModel binds
    every live node's playhead to one shared TransportState (see its class
    comment), so "where am I in beats" and "what's the current tempo" both
    come from there rather than this class tracking either itself.

    DESIGN NOTE, RT-safety of the pattern hand-off: setPattern() runs on the
    message thread (ProjectController, in response to a UI edit) while
    processBlock() runs on the audio thread — a plain std::vector swap would
    race. The hand-off is a TripleBuffer (exchange scheme, see its class
    comment). It replaced a round-robin of three slots and one published
    index, which a fast burst of edits could lap mid-read, the shape that
    crashed ModulationRouter. Every copy is a bounded, fixed-capacity array
    copy, no allocation.

    DESIGN NOTE, MIDI buffer capacity: processBlock() calls
    juce::MidiBuffer::addEvent() into the buffer AudioProcessorGraph passes
    in, which this class doesn't own and so can't pre-size in prepareToPlay()
    the way §2.3 would otherwise ask for. In steady state this doesn't
    allocate: MidiBuffer's backing store only grows, never shrinks, on
    clear(), and a pattern capped at maxNotes emits at most maxNotes*3 events
    in the pathological case of every note starting or ending in the same
    block (a steal-off, its own on, and its own off, all in one block — see
    processBlock()'s own steal-off DESIGN NOTE) — capacity stabilises after
    the first few blocks and stays there.
*/
/*
    DESIGN NOTE, Piano Roll v2 phase 2 (hear and play):

    Audition (D6 A). queuePreview() pushes a note on or off into a single-
    producer single-consumer ring (message thread writes, audio thread
    reads). processBlock() drains it at sample 0 of every block, transport
    running or not, and merges it into the MIDI out, so the editor's keys
    play through whatever instrument the node feeds. A preview note the
    editor never releases is released by releasePreviews().

    MIDI In and Arm (D4 A). The node takes MIDI in. Input always passes
    straight through to the MIDI out, armed or not, so a player hears
    themselves over the pattern. While Arm is on and the transport plays,
    note on and off events are also captured, stamped with the absolute
    transport beat, into a fixed-size heap array published by count
    (MidiRecorderProcessor's capture shape). The message thread drains it
    with takeCapturedNotes(), pairs the events into notes, and the
    ProjectController merges them into the pattern as one undo step.

    Step input. Every incoming note-on also lands in a second small ring
    the editor polls (takeInputNotes) while its step cursor is on, with a
    count of keys still held, so a chord lands on one step.
*/
class PianoRollProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;
    static constexpr PortId midiOutPortId = 1;
    static constexpr PortId midiInPortId = 2;

    [[nodiscard]] static ParamDescriptor makeArmParam()
    {
        return { armParamId, "Arm", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }
    [[nodiscard]] static PortDescriptor makeMidiInPort()
    {
        return { midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 };
    }

    PianoRollProcessor();

    void setParamValue (uint32_t paramId, float value) override;
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }

    // Audition, message thread only. Pitch 0..127, velocity 0..1.
    void queuePreview (int pitch, float velocity, bool on) noexcept;
    void releasePreviews() noexcept;

    // Recording, message thread only. Pairs every event captured since the
    // last call into notes, absolute transport beats. Notes still held are
    // closed at `endBeat` when `closeOpen` is set (transport stopped or
    // disarmed), otherwise kept open for the next call.
    [[nodiscard]] std::vector<MidiNoteDescriptor> takeCapturedNotes (double endBeat, bool closeOpen);

    // Phase 4 lanes, message thread only. See the lanes DESIGN NOTE below.
    void setLanes (const std::vector<PianoRollLane>& lanes);
    // Audio thread never frees a cell; null stops publishing. Lane id 1..max.
    void setLaneOutputCell (int laneId, SourceValueBlock* cell) noexcept;

    // Step input, message thread only.
    struct InputNote { int pitch; float velocity; };
    [[nodiscard]] std::vector<InputNote> takeInputNotes();
    [[nodiscard]] int heldInputNotes() const noexcept { return heldInputCount.load (std::memory_order_relaxed); }

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    // Message-thread only — see this class's own DESIGN NOTE above.
    void setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats);

    // Arrangement panel (Piano Roll lanes): true while the node has a lane
    // in the arrangement. The pattern stops looping: the local beat IS the
    // song position, so every note plays once at its own startBeat while the
    // transport plays, notes past lengthBeats included. lengthBeats is kept
    // but unused. Switching mode releases every sounding note. Set by
    // ProjectController::publishNodeArrangementModes; never saved, the lane
    // is. Any thread may call it.
    void setArrangementMode (bool on) noexcept { arrangementModeValue.store (on, std::memory_order_relaxed); }
    [[nodiscard]] bool isArrangementMode() const noexcept { return arrangementModeValue.load (std::memory_order_relaxed); }

    // Notes a pattern holds; setPattern drops the rest. Sized for a whole
    // song on one Piano Roll lane, not just a short loop.
    static constexpr int maxNotes = 4096;

    const juce::String getName() const override { return "Piano Roll"; }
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
    struct PatternSnapshot
    {
        std::array<MidiNoteDescriptor, maxNotes> notes {};
        int count = 0;
        double lengthBeats = 16.0;
    };

    TripleBuffer<PatternSnapshot> patterns;   // message thread writes, audio thread reads

    // Audio-thread only. Indexed by MIDI pitch; each slot holds the
    // pattern-note index (into the currently rendered PatternSnapshot) that
    // most recently turned that pitch on, or -1 if it isn't sounding. See
    // processBlock()'s DESIGN NOTE for why this needs to be a note identity
    // rather than a plain per-pitch "is it sounding" bit.
    bool releaseAllOnNextBlock = true;
    std::array<int, 128> soundingNoteIndex;

    // Arrangement panel: a seek or loop wrap releases every sounding note.
    PlayheadJumpDetector jumpDetector;

    std::atomic<bool> arrangementModeValue { false };
    bool lastArrangementMode = false;   // audio-thread only

    // Audio-thread only: one block's note-on/off candidates, see
    // processBlock(). A member, not a stack array: at maxNotes it is far
    // too large for an audio thread's stack. noteIndex identifies which
    // pattern note (by array index) a candidate belongs to.
    struct Event { int sampleOffset; bool noteOn; int pitch; float velocity; int noteIndex; };
    std::array<Event, maxNotes * 2> events;

    // Audio-thread only. Built fresh (via clear() + addEvent) every
    // processBlock() call - a member so no fresh allocation happens each
    // block, sized once in prepareToPlay and cleared (not reallocated,
    // MidiBuffer::clear() is clearQuick()) every block. Same "member
    // buffer sized once, never reallocated on the audio thread" precedent
    // ReverbProcessor::dryBuffer already set.
    juce::MidiBuffer scratchOutput;

    double currentSampleRate = 44100.0;

    // ---- phase 2, see the DESIGN NOTE above the class ----

    std::atomic<bool> armed { false };

    struct PreviewEvent { int pitch; float velocity; bool on; };
    static constexpr int previewCapacity = 256;   // power of two
    std::array<PreviewEvent, previewCapacity> previewRing {};
    std::atomic<uint32_t> previewWrite { 0 }, previewRead { 0 };
    std::atomic<bool> releasePreviewsRequested { false };
    std::array<bool, 128> previewSounding {};   // audio-thread only

    struct CapturedEvent { double beat; int pitch; float velocity; bool on; };
    static constexpr int maxCapturedEvents = 32768;
    std::vector<CapturedEvent> captured;   // sized once in the constructor
    std::atomic<int> capturedCount { 0 };
    std::atomic<bool> captureResetRequested { false };
    // Message-thread only: how far takeCapturedNotes has read, and the
    // notes it has seen start but not end yet, per pitch.
    int capturedDrained = 0;
    std::array<MidiNoteDescriptor, 128> captureOpen {};
    std::array<bool, 128> captureIsOpen {};

    static constexpr int inputCapacity = 128;   // power of two
    std::array<InputNote, inputCapacity> inputRing {};
    std::atomic<uint32_t> inputWrite { 0 }, inputRead { 0 };
    std::atomic<int> heldInputCount { 0 };
    std::array<bool, 128> inputHeld {};   // audio-thread only

    // Audio-thread only: this block's incoming MIDI, copied before the
    // shared in/out buffer is cleared.
    juce::MidiBuffer inputScratch;

    void handleInput (const juce::MidiBuffer& input, bool capture, double blockStartPpq, double beatsPerSample);

    /*
        DESIGN NOTE, phase 4 lanes and chance:

        setLanes() copies every lane's points into a fixed-capacity
        LaneSnapshot (no allocation on either side) handed over through a
        second TripleBuffer, the pattern's own scheme. processBlock()
        evaluates each lane at the pattern's beat, looping with it (song
        beat in arrangement mode), in sub-steps of laneStepSamples:
        - A CC lane sends its 0..127 value when it changes; pitch bend sends
          14 bits. Only while the transport plays; a jump or a stop resends
          from scratch on the next play. A bend left off centre is centred
          on Stop and when no bend lane is left, or the receiver stayed
          bent for every later note, preview and MIDI In included.
        - A mod lane writes every sample of its router-owned SourceValueBlock
          (LfoProcessor's output-cell contract), stopped or not, so a param
          it drives follows the curve under the playhead.

        Chance (MidiNoteDescriptor::chance) is rolled per note-on from a
        juce::Random owned by the audio thread. A note that loses the roll
        is skipped whole: its off is never emitted because the ownership
        walk only releases a pitch the same note turned on.
    */
    static constexpr int laneStepSamples = 32;

    struct LaneSnapshot
    {
        struct Lane
        {
            int id = 0;
            PianoRollLaneKind kind = PianoRollLaneKind::Cc;
            int cc = 1;
            int numPoints = 0;
            std::array<AutomationCurvePoint, maxPianoRollLanePoints> points {};
        };
        std::array<Lane, maxPianoRollLanes> lanes {};
        int count = 0;
    };
    // Heap: three snapshots are ~200KB, and tests build this class on the stack.
    std::unique_ptr<TripleBuffer<LaneSnapshot>> laneBuffers = std::make_unique<TripleBuffer<LaneSnapshot>>();
    std::array<std::atomic<SourceValueBlock*>, maxPianoRollLanes + 1> laneCells {};   // by lane id
    std::array<int, maxPianoRollLanes> lastLaneValue {};   // audio-thread only, -1 = resend
    bool bendOffCentre = false;   // audio-thread only: the last bend sent was not 8192
    juce::Random chanceRandom;   // audio-thread only

    void renderLanes (const LaneSnapshot& lanes, juce::MidiBuffer& out, int numSamples, double startBeat,
                      double beatsPerSample, double loopBeats, bool playing);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRollProcessor)
};

} // namespace loom
