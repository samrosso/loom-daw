#pragma once

#include "BarQuantizedStart.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "RtTakeWriter.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Stereo Audio In -> Audio Out (a passthrough tap, not a sink — other
    nodes may still be chained after it), tapping the signal to a WAV file
    on disk while armed and the shared TransportState (see that class) is
    playing. Backs NodeKind::Recorder.

    This is the first Loom node that touches a filesystem anywhere near the
    audio path — §2.3's real-time-safety rule (nothing reachable from
    processBlock() may allocate, lock, throw, or make a syscall) is still
    fully upheld; every actual disk operation (creating the take file,
    scanning for the next take number, flushing, closing) runs on the
    message thread or JUCE's own background juce::TimeSliceThread, never on
    the audio thread. processBlock() only ever calls an already-open
    RtTakeWriter::write() (a lock-free FIFO push
    into a buffer sized once at construction — confirmed against the
    vendored juce_AudioFormatWriter.cpp: AbstractFifo::prepareToWrite/
    finishedWrite plus a plain AudioBuffer::copyFrom, no allocation, no
    lock) — the same JUCE-provided pattern ThirdParty/JUCE/examples/Audio/
    AudioRecordingDemo.h uses, per AGENTS.md gotcha #4's precedent of
    trusting a real compiling example over docs/loom-build-guide.md's
    pseudocode.

    DESIGN NOTE, writer lifetime hand-off: a ThreadedWriter must be created
    (disk I/O — take-number scan, file creation) BEFORE the exact block
    recording should start, since "the instant transport starts playing
    while armed" has to be genuinely sample-accurate, not "whenever the
    message thread next gets around to it." That rules out creating the
    file reactively once processBlock() itself notices playback started.
    Instead armAndPrepare() (message-thread-only, called by
    ProjectController — see its own comment for the three call sites) opens
    the take file eagerly, the moment it can, and hands the fresh writer to
    the audio thread via a lock-free single-item mailbox: `readyWriter`, an
    std::atomic<ThreadedWriter*> written once by the message thread and
    consumed (via exchange, so it's a one-shot hand-off) by processBlock()
    on the first block where `armed && transport.isPlaying()` holds while
    it has no writer yet. That check runs every such block, not only on the
    block the condition turns true: arming while already playing sets
    `armed` before the file is open, so an edge-only attempt would miss.
    From then on the raw pointer is audio-thread-EXCLUSIVE state
    (`activeWriter`, a plain, non-atomic member — processBlock() runs
    strictly one block at a time, so nothing else ever touches it while
    the audio thread owns it). The reverse hand-off works the same way in
    reverse: on the block where the record condition goes back to false,
    processBlock() publishes the same pointer into `retiredWriter` (message-
    thread-read) and forgets its own local copy — it does NOT delete
    anything itself, since a ThreadedWriter's destructor flushes and closes
    the underlying file, real (if brief) disk I/O the audio thread must
    never perform. finalizeActiveTake() (again message-thread-only) is what
    actually reclaims and deletes it. This two-atomic mailbox (one
    direction each way) is the same class of primitive as
    TransportState/LevelTapProcessor's single atomics and
    PianoRollProcessor's triple buffer — sized to the smallest thing that's
    still provably race-free for this specific hand-off, not a mutex (see
    §2.3: "may... lock" is a hard rule here, not a soft preference, even
    though JUCE's own AudioRecordingDemo.h uses a plain juce::CriticalSection
    for the equivalent swap — that demo's audio callback thread is real-time
    too, so this is a deliberate, stricter choice for this codebase, not an
    oversight of the reference).

    DESIGN NOTE, Arm vs. the actual record side effect: Arm
    (armParamId) is an ordinary persisted ParamDescriptor like any other
    node's toggle, so it rides the exact same generic
    GraphModel::setParam -> ParameterizedNode::setParamValue path every
    other param uses — including the restore loop a project load/undo/redo
    replays directly against a freshly-constructed processor
    (GraphModel::addLiveNode). setParamValue() here therefore does nothing
    but flip the plain `armed` atomic — never opens a file — because that
    restore path must stay side-effect-free (reloading a project that
    happened to be saved mid-arm should show the toggle lit, not silently
    start writing a new take file the instant the project opens). The real
    side effects — armAndPrepare()/finalizeActiveTake() — are only ever
    called from ProjectController, at the three moments they're actually
    safe/meaningful: play() (arms already latched before playback starts),
    setParam()'s own Recorder-specific branch (arming while already
    playing, or disarming mid-recording — both need to take effect
    immediately, not wait for the next play()), and stop() (finalize
    whatever was in flight). See ProjectController.cpp's own comments at
    each call site.

    DESIGN NOTE, Monitor vs. Input Gain: Input Gain (smoothed, ~20ms ramp —
    same shape GainProcessor's own gain param uses) is applied ONLY to the
    copy of the signal captured to disk, never to Audio Out — Loom is a
    modular graph, not a fixed mixer channel strip with an implicit monitor
    bus, so there has to be a way to route the live input elsewhere in the
    graph while recording without also hearing it doubled or gain-staged
    differently than what's on tape. Monitor is the separate toggle that
    actually controls Audio Out: on, the dry (pre-gain, unity) input passes
    through untouched; off, Audio Out is silence while capture continues
    unaffected — chosen over "Monitor also applies Input Gain" specifically
    so turning monitoring on/off can never itself change what's being
    recorded.

    DESIGN NOTE, take numbering/empty-file cleanup: output files are named
    "Take N.wav" (N = 1 + the highest existing "Take <n>.wav" already in the
    destination folder, scanned fresh — message-thread, at armAndPrepare()
    time — rather than a counter kept in memory, so numbering survives a
    restart/reload and never collides with a file created by a previous
    session). Every live Recorder node in one project shares one folder and
    therefore one numbering sequence in this pass — v1 scope, see
    ProjectController::recordingsFolderForCurrentProject's own comment for
    why a per-node subfolder wasn't worth the extra plumbing here. If a take
    is finalized having genuinely never received a single sample (armed then
    immediately disarmed before transport ever reached a playing block, or
    armed-but-never-played), the header-only file is deleted rather than
    left behind — armAndPrepare()/disarmAndFinalize() are cheap enough that
    a stray tap-and-release shouldn't clutter the folder with an empty
    "Take 3.wav" a user has to clean up by hand.

    DESIGN NOTE, live waveform hand-off: RecorderNode.tsx's in-progress
    waveform panel needs coarse (~12Hz) min/max peak buckets streamed off
    the audio thread while a take is in flight. This does NOT need
    ModulationRouter's full lock-free triple buffer (see its own class
    comment) — that scheme exists because ITS writer can legitimately
    republish a whole snapshot many times before a single read completes,
    so reader and writer can never be allowed to believe they own the same
    buffer. This hand-off has a different, strictly simpler shape: the
    audio thread only ever APPENDS a finished bucket past the last one it
    published, never rewrites an already-published slot, and the reader
    never needs a consistent view across multiple buckets (each one, once
    published, is immutable forever). That access pattern is exactly the
    textbook single-producer/single-consumer "publish by count" idiom: a
    plain `std::array<WaveformBucket, maxWaveformBuckets>` written directly
    by the audio thread at index `waveformBucketCount`, with the count
    itself published via `memory_order_release` strictly AFTER the bucket's
    two floats are written, and read via `memory_order_acquire` by the
    message thread, which only ever reads indices below whatever count it
    last observed. The release/acquire pairing is what makes this
    provably race-free rather than merely usually-fine: it guarantees the
    reader can never observe an incremented count before it observes the
    bucket data that count now claims is valid. Getting the order backwards
    (publishing the count before writing the bucket, or using
    memory_order_relaxed instead of acquire/release) would be a genuine
    data race — the compiler and CPU are both free to reorder absent that
    ordering, so the reader could read a torn/stale bucket even though x86's
    strong store ordering would likely hide it in casual testing. A second
    atomic, `waveformGeneration`, bumped at the exact same processBlock()
    edge that already resets `recordedSamples` to 0 for a new take, is the
    RESET signal RecorderNode.tsx's accumulator watches for — deliberately
    not inferred from "bucket count went down," since two takes that both
    happen to produce the same small bucket count across one 30Hz poll
    boundary would otherwise look unchanged instead of reset. Bounded at
    maxWaveformBuckets (see its own comment) so nothing here ever
    reallocates; beyond that a take simply stops gaining visual detail
    while recording to disk continues completely unaffected.

    DESIGN NOTE, take history: getTakeHistory()/getTakeFile() back
    RecorderNode.tsx's take list and per-take Export button. This is
    in-memory, message-thread-only state (populated in disposeCurrentWriter()
    the moment a take is confirmed non-empty and its file closed) and
    deliberately does NOT survive an app restart or project reload — every
    Recorder node in a project still shares one folder/numbering sequence
    (see the "take numbering" DESIGN NOTE above), so there is no reliable
    way to reconstruct "which of the files already in that folder belong to
    THIS node" after the fact; tracking history live as each node produces
    its own takes sidesteps that ambiguity entirely rather than trying to
    solve it by parsing the shared folder. Export (ProjectController::
    exportRecorderTake) always resolves a take by this node's own index into
    this history, never by a raw path handed back from the frontend.
*/
class RecorderProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;
    static constexpr uint32_t monitorParamId = 2;
    static constexpr uint32_t inputGainParamId = 3;
    // Input Gain is dB, same range as the Resampler's - see DecibelRange.
    static constexpr DecibelRange inputGainRange { -24.0f, 24.0f, false };
    static constexpr uint32_t bitDepthParamId = 4;   // stepped: 0=16-bit, 1=24-bit, 2=32-bit float

    RecorderProcessor();
    ~RecorderProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only — see this class's own DESIGN NOTE. Opens a fresh
    // "Take N.wav" in `folder` (creating it if it doesn't exist yet) and
    // publishes the writer for the audio thread to pick up on the next
    // block where the record condition is true; a no-op (returns true) if a
    // take is already prepared/in flight, so repeated calls (e.g. every
    // play()) are safe. Returns false, logged, if the folder can't be
    // created/written to, the sample rate isn't known yet, or the format
    // rejects the writer.
    bool armAndPrepare (const juce::File& folder);

    // Message-thread only — see this class's own DESIGN NOTE. Reclaims
    // whatever writer is currently in flight (whether the audio thread ever
    // actually started using it or not), bounded-wall-clock-waiting for the
    // audio thread to hand it back if necessary, then flushes/closes the
    // file (deleting it first if nothing was ever written into it). A safe
    // no-op if no take is currently in flight. Deliberately does NOT touch
    // the `armed` atomic — a plain transport stop must finalize the
    // current take's file without disarming the node, so it's ready to
    // start a fresh take the next time playback resumes; see
    // ProjectController.cpp's own call sites for the one place disarming
    // actually happens.
    void finalizeActiveTake();

    // Message-thread only. Ctrl+click arm: the next take starts on the next
    // bar line instead of the first block it can (BarQuantizedStart). Call
    // before arming; disarming (setParamValue) cancels it.
    void requestStartAtNextBar() noexcept { barStart.request(); }

    // UI readouts — message-thread-safe atomics, the same single-writer
    // (audio thread)/single-reader (message thread) contract
    // TransportState/LevelTapProcessor/SamplerProcessor::
    // getCurrentPlaybackFraction all already establish.
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isWaitingForBar() const noexcept { return barStart.isPending(); }
    [[nodiscard]] double getElapsedRecordSeconds() const noexcept;
    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Live waveform — see this class's own "live waveform hand-off" DESIGN
    // NOTE. `minPeak`/`maxPeak` are combined across both captured channels,
    // matching ProjectController::getSampleWaveformWindow's own convention.
    struct WaveformBucket
    {
        float minPeak = 0.0f;
        float maxPeak = 0.0f;
    };
    static constexpr int maxWaveformBuckets = 45000;   // ~62 minutes at the 12Hz bucket rate below

    struct WaveformDelta
    {
        std::vector<float> minPeaks;
        std::vector<float> maxPeaks;
        int count = 0;
        int generation = 0;
    };

    // Message-thread pull, mirroring ProjectController::
    // getSampleWaveformWindow's "fetch on demand, never pushed" contract for
    // bulk float data. Returns only buckets published after `sinceCount`
    // (clamped defensively into [0, current count]); `count`/`generation` in
    // the result are the fresh, authoritative values as of this call — the
    // caller's new baseline.
    [[nodiscard]] WaveformDelta getWaveformSince (int sinceCount) const;

    [[nodiscard]] int getWaveformBucketCount() const noexcept { return waveformBucketCount.load (std::memory_order_acquire); }
    [[nodiscard]] int getWaveformGeneration() const noexcept { return waveformGeneration.load (std::memory_order_acquire); }

    // Take history — see this class's own "take history" DESIGN NOTE.
    struct TakeRecord
    {
        juce::File file;
        juce::String fileName;
        double durationSeconds = 0.0;
        juce::int64 sizeBytes = 0;
        juce::Time recordedAt;
        int bitDepth = 16;   // the bits ACTUALLY baked into this take's writer, not necessarily the current param value
    };

    // Message-thread-only, oldest-first (index 0 = first take recorded this
    // session). A copy, not a reference, so callers can't alias state that
    // a project-load/undo boundary might destroy/rebuild out from under them.
    [[nodiscard]] std::vector<TakeRecord> getTakeHistory() const { return takeHistory; }

    // Message-thread-only. The take file at `takeIndex` (0 = oldest, into
    // getTakeHistory()'s own ordering), or an invalid juce::File{} if out of
    // range — see ProjectController::exportRecorderTake's own comment for
    // why export resolves through this rather than trusting a raw path.
    [[nodiscard]] juce::File getTakeFile (int takeIndex) const;

    const juce::String getName() const override { return "Recorder"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    // AudioProcessor's remaining pure virtuals — same "no plugin-style
    // editor/program/state surface" no-ops every other native node here
    // uses (see GainProcessor.h).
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
    // Reclaims whatever writer `preparedWriter` currently owns (flush/close
    // via its destructor), deleting the take file first if it turns out
    // nothing was ever written into it — see this class's own "take
    // numbering/empty-file cleanup" DESIGN NOTE. Message-thread only,
    // shared by finalizeActiveTake() and the destructor.
    void disposeCurrentWriter();

    // A dedicated background thread per node (started once, in the
    // constructor, reused across every take this node ever records) —
    // same shape ThirdParty/JUCE/examples/Audio/AudioRecordingDemo.h's own
    // AudioRecorder uses. Declared before preparedWriter so it outlives
    // every ThreadedWriter that references it.
    juce::TimeSliceThread backgroundThread { "Recorder" };

    // Message-thread-owned for as long as a take is in flight (whether
    // sitting in `readyWriter`, actively referenced by the audio thread's
    // own `activeWriter`, or sitting in `retiredWriter` awaiting
    // finalization) — see this class's own "writer lifetime hand-off"
    // DESIGN NOTE. Its raw .get() is what actually moves through the two
    // atomics below; this unique_ptr is never touched off the message
    // thread.
    std::unique_ptr<RtTakeWriter> preparedWriter;
    juce::File currentTakeFile;     // message-thread only
    bool takeInFlight = false;      // message-thread only

    // Message thread -> audio thread: a freshly prepared writer, waiting to
    // be picked up on the next block where recording should start.
    // Consumed via exchange (one-shot).
    std::atomic<RtTakeWriter*> readyWriter { nullptr };

    // Audio thread -> message thread: a writer the audio thread just
    // stopped using (record condition went false), waiting for
    // finalizeActiveTake() to reclaim and close it. Consumed via exchange.
    std::atomic<RtTakeWriter*> retiredWriter { nullptr };

    // Audio-thread-exclusive once picked up from readyWriter — see this
    // class's own DESIGN NOTE for why this can be a plain, non-atomic
    // pointer despite crossing threads over its lifetime.
    RtTakeWriter* activeWriter = nullptr;
    BarQuantizedStart barStart;

    std::atomic<bool> armed { false };
    std::atomic<bool> recording { false };   // true only while activeWriter is actually being fed
    std::atomic<bool> monitorEnabled { true };
    std::atomic<int> bitDepthChoice { 0 };   // 0=16, 1=24, 2=32-float — read once, at armAndPrepare() time
    ModulatableParam inputGain { 1.0f };

    std::atomic<int64_t> recordedSamples { 0 };   // audio-thread-written, for getElapsedRecordSeconds()
    std::atomic<bool> everWroteSamples { false };  // audio-thread-written, for the empty-take cleanup above
    double currentSampleRate = 44100.0;

    // Peak/RMS meter — LevelTapProcessor's exact ballistics (asymmetric
    // instant-attack/~300ms-decay peak; symmetric ~300ms EMA RMS),
    // duplicated rather than shared since LevelTapProcessor's helpers are
    // anonymous-namespace-private to its own .cpp — measured on the
    // POST-gain (what's actually hitting the take file) signal, not the
    // raw input, so the reading answers "will this recording clip," the
    // question an input-trim meter actually exists to answer.
    std::atomic<float> peakLevel { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };
    float peakDecayCoeff = 0.0f;
    float rmsSmoothingCoeff = 0.0f;

    // Gain-applied copy of the input, sized once in prepareToPlay and never
    // reallocated on the audio thread — same "sized once, never
    // reallocated" precedent SaturationProcessor::dryBuffer/FilterProcessor's
    // ramp-copy buffer already establish. Always exactly stereo, matching
    // the writer's own fixed 2-channel format regardless of how many
    // channels the live input bus actually carries.
    juce::AudioBuffer<float> captureScratch;

    // Live waveform — see this class's own "live waveform hand-off" DESIGN
    // NOTE. `waveformBuckets` is audio-thread-written-only storage; the
    // message thread only ever reads indices below the last acquire-loaded
    // `waveformBucketCount`, never writes. The three `waveformAccum*` fields
    // are audio-thread-only scratch (this block's in-progress bucket, not
    // yet flushed).
    std::array<WaveformBucket, maxWaveformBuckets> waveformBuckets {};
    std::atomic<int> waveformBucketCount { 0 };
    std::atomic<int> waveformGeneration { 0 };
    int waveformSamplesPerBucket = 1;   // recomputed in prepareToPlay()
    float waveformAccumMin = 0.0f;
    float waveformAccumMax = 0.0f;
    int waveformAccumSamples = 0;

    // Take history — see this class's own "take history" DESIGN NOTE.
    // Message-thread-only, unbounded (small, heap, never audio-thread-
    // reachable — RecorderNode.tsx's own take list is what's scrollable/
    // capped, not this).
    std::vector<TakeRecord> takeHistory;
    int currentTakeBits = 16;   // captured in armAndPrepare(), read back in disposeCurrentWriter() — the bit
                                 // depth param could change mid-take before the take is finalized

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RecorderProcessor)
};

} // namespace loom
