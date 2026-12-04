#pragma once

#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    MIDI-in, MIDI-out: a pure passthrough tap, backing NodeKind::MidiRecorder
    — see that enum entry's own comment for the "freeze, don't loop" scope
    decision this class implements. Structurally the same "single ordinary
    AudioProcessor, no audio buses" shape as MidiTransposeProcessor/
    ScaleFitProcessor, but simpler: capture is read-only, so processBlock()
    only ever iterates the incoming juce::MidiBuffer — it never clears,
    rebuilds, or swaps it. Passthrough is therefore structurally guaranteed,
    not just documented.

    Reads position from AudioProcessor::getPlayHead(), same as
    PianoRollProcessor/RecorderProcessor — GraphModel binds every live node's
    playhead to one shared TransportState.

    DESIGN NOTE, arm lifecycle: shares RecorderProcessor's exact "Arm vs. the
    actual side effect" split. setParamValue() only flips the plain `armed`
    atomic — never touches capture state — because it's also called
    generically by the project-load/undo/redo restore loop
    (GraphModel::addLiveNode), which must stay side-effect-free. The real
    side effects (armAndPrepare()/finalizeActiveTake()) are only ever called
    from ProjectController, at the same three call sites RecorderProcessor
    uses: play() (already-armed nodes before playback starts), setParam()'s
    own MidiRecorder-specific branch (arm/disarm mid-playback), and stop()
    (finalize whatever was in flight).

    DESIGN NOTE, capture hand-off direction: unlike PianoRoll/Sequencer's
    triple buffer (message thread writes a pattern, audio thread reads it),
    this class's data flows the OPPOSITE direction — the audio thread
    produces captured events, the message thread drains them once, at
    finalizeActiveTake() time. That's exactly RecorderProcessor's own live-
    waveform-bucket shape: the audio thread only ever APPENDS past the last
    published index of a fixed std::array, publishing the new count via
    memory_order_release; finalizeActiveTake() does one full "since 0" drain
    under memory_order_acquire once capture has stopped. `captureGeneration`
    is bumped at the same rising edge that resets the count, the same "reset
    signal" precedent RecorderProcessor::waveformGeneration establishes, for
    a live UI counter to detect a fresh take rather than inferring it from
    the count merely going down.

    DESIGN NOTE, note pairing: raw captured note-on/note-off events are
    paired into MidiNoteDescriptors entirely on the message thread, inside
    finalizeActiveTake() — a one-shot pass over the whole take, using local
    per-pitch "currently open" scratch state that starts fresh every call, so
    there is no stale pairing state to reset between takes. Same-pitch
    retrigger with no note-off in between closes the earlier instance at the
    new note-on (mirrors PianoRollProcessor's own note-identity handling);
    a stray note-off with no open note is ignored; anything still open when
    capture stopped is force-closed at that point (mirrors PianoRoll's own
    "force note-off for anything still sounding" convention). Every captured
    beat position is stored ABSOLUTE (raw transport ppq) and normalized to
    the take's own start (captureStartBeatPosition) only at pairing time, so
    processBlock() itself needs no cross-block state beyond that one atomic.

    DESIGN NOTE, take history: session-only, in-memory — same "can't
    reliably reconstruct which takes belong to this node after a restart"
    rationale as RecorderProcessor::takeHistory, doubly true here since
    nothing is ever written to disk. Unlike RecorderProcessor's file-
    reference-only records, each TakeRecord holds its own full notes vector
    (bounded by maxCapturedEvents, worst case a few hundred KB) since there's
    no file on disk to point back to instead.
*/
class MidiRecorderProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;

    MidiRecorderProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread only — see this class's own "arm lifecycle" DESIGN
    // NOTE. Idempotent (returns true, no-op) if a take is already in
    // flight, so repeated calls (e.g. every play()) are safe. Unlike
    // RecorderProcessor::armAndPrepare(), there's no disk I/O to fail on —
    // this only tracks lifecycle state for finalizeActiveTake()'s guard.
    bool armAndPrepare();

    struct FinalizeResult
    {
        bool committed = false;
        std::vector<MidiNoteDescriptor> notes;
        double lengthBeats = 0.0;
    };

    // Message-thread only — see this class's own "arm lifecycle" and "note
    // pairing" DESIGN NOTEs. Bounded-wall-clock-waits (up to 250ms, same
    // bound RecorderProcessor::finalizeActiveTake() uses) for the audio
    // thread to have actually observed the falling edge, since that's
    // detected inside processBlock() itself and could otherwise race a
    // message-thread caller that just stopped transport or disarmed. Then
    // drains and pairs whatever was captured, adds a TakeRecord to history
    // if any notes resulted, and returns them for the caller to commit as
    // the node's live/persisted pattern. A safe no-op (committed == false)
    // if no take is currently in flight, or if the take captured no notes.
    FinalizeResult finalizeActiveTake();

    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }
    [[nodiscard]] double getElapsedRecordSeconds() const noexcept;
    [[nodiscard]] int getCapturedEventCount() const noexcept { return capturedEventCount.load (std::memory_order_acquire); }
    [[nodiscard]] bool didOverflow() const noexcept { return captureOverflowed.load (std::memory_order_relaxed); }

    // Take history — see this class's own "take history" DESIGN NOTE.
    struct TakeRecord
    {
        std::vector<MidiNoteDescriptor> notes;
        double lengthBeats = 0.0;
        juce::Time recordedAt;
    };

    // Message-thread-only, oldest-first (index 0 = first take recorded this
    // session). A copy, not a reference, same "callers can't alias state a
    // project-load/undo boundary might destroy" contract
    // RecorderProcessor::getTakeHistory() establishes.
    [[nodiscard]] std::vector<TakeRecord> getTakeHistory() const { return takeHistory; }

    const juce::String getName() const override { return "MIDI Recorder"; }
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
    struct CapturedMidiEvent
    {
        double beatPosition = 0.0;   // absolute transport ppq, not take-relative — see class DESIGN NOTE
        int pitch = 0;
        float velocity = 0.0f;
        bool noteOn = false;
    };

    // Bounded, sized generously — a dense arpeggio at 8 notes/sec for a full
    // hour is ~28800 note-on/off pairs; this comfortably covers a
    // multi-hour worst case with room to spare. Past this, capture latches
    // captureOverflowed and silently drops further events rather than
    // reallocating — §2.3.
    static constexpr int maxCapturedEvents = 65536;

    // Message-thread pull, mirroring RecorderProcessor::getWaveformSince's
    // "fetch on demand" contract. Called once, from 0, by
    // finalizeActiveTake() — see class DESIGN NOTE.
    [[nodiscard]] std::vector<CapturedMidiEvent> drainCapturedEvents() const;

    // Message-thread only. Pairs raw note-on/off events (already in
    // chronological order — processBlock() only ever appends) into
    // MidiNoteDescriptors, normalizing each beat position against
    // `takeStartBeat` so the result is pattern-relative (starts at 0), the
    // same convention every other MidiNoteDescriptor-producing node uses.
    // `takeEndBeat` closes anything still open when capture stopped.
    [[nodiscard]] static std::vector<MidiNoteDescriptor> pairEvents (
        const std::vector<CapturedMidiEvent>& events, double takeStartBeat, double takeEndBeat);

    // Heap-backed, not a std::array direct member — at ~24 bytes/event this
    // is ~1.5MB, too large to sit inline in every MidiRecorderProcessor
    // instance (a production instance is always heap-allocated via
    // make_unique, so that alone would be harmless, but every test in this
    // codebase's own precedent stack-allocates the processor under test
    // directly — RecorderProcessor proc; etc. — and 1.5MB inline blew that
    // stack). Sized exactly once, in the constructor (message-thread-only,
    // long before any processBlock call) via resize(), and never resized
    // again after that — every write below is a plain, bounded operator[]
    // into already-allocated storage, exactly as RT-safe as a fixed array
    // would have been (§2.3: allocation is fine here, it just can't happen
    // ON the audio thread).
    std::vector<CapturedMidiEvent> capturedEvents;
    std::atomic<int> capturedEventCount { 0 };    // publish-by-count, audio-thread-written
    std::atomic<int> captureGeneration { 0 };      // bumped on every take's rising edge — see class DESIGN NOTE
    std::atomic<bool> captureOverflowed { false };
    std::atomic<double> captureStartBeatPosition { 0.0 };
    // Updated at the end of every actively-capturing block (not just once
    // when capture stops) — see processBlock()'s own "falling edge" comment
    // for why: TransportState::stop() resets its sample clock to 0, which
    // can already have happened by the time the falling-edge block runs, so
    // reading ppq there would often read back 0 instead of the real
    // position capture actually stopped at.
    std::atomic<double> captureEndBeatPosition { 0.0 };

    std::atomic<bool> armed { false };
    std::atomic<bool> recording { false };   // true only while armed && transport is playing
    std::atomic<int64_t> recordedSamples { 0 };   // audio-thread-written, for getElapsedRecordSeconds()
    double currentSampleRate = 44100.0;

    bool wasCapturing = false;   // audio-thread-only edge detector

    // Arrangement panel held-state audit, audio-thread only: keeps a take's
    // beats running forward across a seek or loop wrap. See processBlock.
    PlayheadJumpDetector jumpDetector;
    double jumpBeatOffset = 0.0;
    double lastCaptureEndPpq = 0.0;
    bool takeInFlight = false;   // message-thread only — guards finalizeActiveTake()/armAndPrepare()

    // Message-thread-only, unbounded (small, heap) — see class "take
    // history" DESIGN NOTE.
    std::vector<TakeRecord> takeHistory;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiRecorderProcessor)
};

} // namespace loom
