#pragma once

#include "../Graph/TempoMap.h"
#include "../Graph/TripleBuffer.h"
#include "AudioLoopStretch.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace loom
{

/**
    A multitrack sample arrangement source, backing NodeKind::AudioLoop — a
    small track-view arranger living inside one graph node. Each track holds
    an arbitrary number of sample clips placed on a shared beat timeline (see
    ResolvedClip below); one MIDI In, one stereo "Audio Out" master mixdown
    bus, plus one stereo Audio Out bus per track, added/removed live via
    addBus(false)/removeBus(false) — see this class's own "dynamic buses"
    DESIGN NOTE below.

    Loop Mode (Loop / One-Shot) and Trigger Mode (Global / Trigger / Hold) are
    independent axes — see loopModeParamId/triggerModeParamId. Six
    combinations, unified by one rule: every mode computes a single "local
    beat" position each render window; Loop submodes wrap that position
    modulo loopLengthBeats (repeats forever), One-Shot submodes never wrap —
    the position runs from 0 to loopLengthBeats once, then the node goes
    silent until retriggered.

    - Global ignores MIDI entirely and is driven by the shared playhead
      (AudioProcessor::getPlayHead(), the same juce::AudioPlayHead binding
      PianoRollProcessor reads position from — see that class's own comment).
      Loop: `fmod(ppqPosition, loopLengthBeats)`, exactly
      PianoRollProcessor::processBlock's own formula, reused verbatim — always
      phase-locked to the absolute song grid regardless of when playback
      started. One-Shot: NOT phase-locked — position is `ppqPosition` minus
      the ppq value captured the instant the transport last started playing,
      so a fresh play press always hears the arrangement from its own start,
      and it does not restart on later loop-length boundaries the way Loop
      does.
    - Trigger/Hold are driven by MIDI note-on/off instead of the transport,
      free-running on this processor's own elapsed-sample counter regardless
      of TransportState::isPlaying() (confirmed: TransportState::getPosition()
      always reports a valid bpm independent of play/stop, so beats-since-
      trigger needs no transport-running dependency). Any note-on (re)triggers
      — this node has no polyphonic/pitch semantics, matching the task spec's
      own pitch-agnostic language. Trigger ignores note-off entirely once
      triggered (matches MidiSwitchMode::Trigger's established "note-on only"
      contract, GraphTypes.h); Hold's note-off always hard-stops immediately,
      in every loop-mode combination, and a MIDI "all notes off" panic message
      forces an immediate stop in both, mirroring SamplerProcessor.h's own
      panic-override comment.

    DESIGN NOTE, dynamic buses: this is the first node in this codebase to
    call AudioProcessor::addBus()/removeBus() on a live instance — every
    existing "dynamic port" mechanism (MixerProcessor's inputs) instead
    pre-allocates a fixed-width bus once and never touches the JUCE bus API at
    all. Confirmed by reading the vendored JUCE source
    (juce_AudioProcessor.cpp) that removeBus() always removes exactly the
    TRAILING bus — there is no arbitrary-index removal — which is why a JUCE
    bus here carries no identity beyond its position: all real per-track state
    (the clip list) lives in this class's own triple-buffered snapshot, never
    in the bus object, so removing logical track T is "erase entry T from the
    snapshot's track array, shift every later track down one slot, then trim
    exactly one bus off whichever end JUCE will let us remove" — see
    removeTrackSlot()'s own comment. canAddBus()/canRemoveBus()/
    canApplyBusCountChange() must be overridden for addBus()/removeBus() to
    do anything at all (both default to a hard "no" on juce::AudioProcessor).
    Bus-count mutation itself — and the accompanying suspendProcessing()/
    releaseResources()/prepareToPlay()/AudioProcessorGraph::rebuild() dance
    JUCE requires around it — lives in GraphModel::addAudioLoopTrack/
    removeAudioLoopTrack, not here, since GraphModel is what owns the live
    graph; this class's own addTrackSlot()/removeTrackSlot() only keep its
    OWN snapshot's track count in lockstep with whatever GraphModel just did
    to the live bus count.

    DESIGN NOTE, sample hand-off: reuses PianoRollProcessor's TripleBuffer,
    generalized one level deeper (a list of tracks, each a list of
    clips, rather than a flat note list) — see setTracks()'s own comment.
    ResolvedClip carries a raw `const juce::AudioBuffer<float>*` rather than
    owning the decoded audio itself: decoding/caching sample files by path is
    ProjectController's job (mirrors SamplerProcessor::setSample() taking an
    already-decoded buffer) — the caller's cache must never evict an entry
    referenced by any currently-published snapshot slot, the same "never
    evicted, peak memory is an accepted tradeoff" precedent
    SamplerProcessor.h's own DESIGN NOTE already sets for a single sample.

    DESIGN NOTE, clip rendering has no persistent per-clip state: unlike
    SamplerProcessor's voices (each needs a persistent envelope/position
    because a note's identity matters across blocks), a clip's audibility and
    exact source-read position are both a pure function of the current local
    beat position — recomputed fresh each render window, nothing to carry
    across blocks per clip. See processBlock()'s own comment for the render-
    window construction this relies on. STILL TRUE for StretchMode::Natural
    and StretchMode::Resample (time-stretch pass, below) — both remain pure
    functions of beat position, Resample is just the same formula with a
    rescaled source-rate ratio. It is NOT true for Wsola/PhaseVocoder — see
    the DESIGN NOTE immediately below for how that's resolved without
    breaking every other guarantee this class makes.

    DESIGN NOTE, time-stretch state (time-stretch pass): ResolvedClip::
    stretchMode selects one of four algorithms (AudioLoopStretch.h) that
    play a clip's cut (lengthBeats, at sourceOffsetSeconds — the same
    meaning in every mode) back at a rate derived from stretchBpm vs. the
    live project tempo, instead of at native rate. lengthBeats itself never
    feeds the stretch ratio — see renderWindow()'s own comment for the exact
    formula and ResolvedClip::stretchBpm's comment for what does. Natural
    (the default, reproducing this node's entire pre-existing behavior
    unchanged) and Resample are both still pure functions of beat position,
    as above. Wsola and
    PhaseVocoder are NOT — grain search/overlap-add and phase-vocoder phase
    accumulation are both inherently sequential, needing real state carried
    from one render call to the next (this is the "central conflict" the
    task that added this pass called out explicitly: WSOLA/phase-vocoder
    stretching is inherently stateful, which this class's own long-standing
    invariant said nothing here ever is).

    Resolved by keeping that state entirely OUTSIDE the existing
    triple-buffered LoopSnapshot, owned instead by stretchVoicePool
    (StretchVoicePool, AudioLoopStretch.h) directly on this long-lived
    AudioLoopProcessor instance — a fixed-size pool of StretchVoice slots,
    each holding one clip's WsolaEngine/PhaseVocoderEngine state,
    audio-thread-only, never published/triple-buffered, and touching NO
    cross-thread hand-off machinery at all. This works because a clip's
    stretchMode reaching the audio thread needs no NEW hand-off — it rides
    the SAME triple-buffered snapshot swap lengthBeats/startBeat/etc.
    already use (setTracks() → publish(), see below), and once it's there,
    correlating that already-delivered data against persistent DSP state is
    a purely audio-thread-side concern with nothing to publish for the state
    itself.

    Keyed by (trackIndex, clipIndex) — array position, the same identity
    convention AudioLoopTrackDescriptor/track ports already use (see
    GraphTypes.h), not a stable clip id (clips have none). A slot also
    tracks which sampleBuffer it was last built against, so a clip replaced
    at the same position (a different file dropped in the same array slot)
    is detected and reset rather than corrupting the new clip's audio with
    the old one's grain/phase history. Garbage collection is entirely
    implicit — StretchVoicePool::acquire() steals the least-recently-touched
    slot on demand; nothing here needs an explicit invalidation hook from
    setTracks()/addTrackSlot()/removeTrackSlot(), all three of which are
    otherwise unchanged by this pass beyond carrying the new field through.

    Continuity across ordinary block-to-block playback (so grains/phase stay
    seamless through a normal, uninterrupted render) versus a hard reset+
    reseek (on a loop wrap, a MIDI retrigger, a One-Shot restart, or simply
    a clip going inaudible for a while) is decided by inference, not an
    explicit "seeked" flag — see WsolaEngine::render's own comment for the
    exact adjacency check. A tempo change alone does NOT force a reset in
    this design (only a genuine timeline discontinuity does) — better than
    the hard-reset-on-tempo-change baseline the task explicitly allowed as
    an acceptable v1 tradeoff, so that allowance is unused here, but is
    still the right fallback if a future change needs one.

    Known v1 limitation, accepted rather than engineered around (same
    "hard reset is an acceptable tradeoff" spirit as above): a fresh
    Wsola/PhaseVocoder reset's very first synthesized grain has no prior
    overlapping grain to sum against, so its onset is measurably quieter
    than steady-state for about one hop's worth of samples (a property of
    overlap-add reconstruction in general, not a bug specific to this
    implementation). This is not reported via getTailLengthSeconds()/
    plugin-latency compensation — that mechanism exists to compensate a
    live input signal's round-trip delay against other parallel graph
    paths, and this node is a SOURCE with no incoming audio signal to delay
    relative to anything; nothing here adds systemic output latency across
    block boundaries (a reset's extra grain synthesis happens synchronously
    within the same processBlock call that needed it), so there is nothing
    for that mechanism to compensate.
*/
class AudioLoopProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t loopModeParamId = 1;     // 0 = Loop, 1 = One-Shot
    static constexpr uint32_t triggerModeParamId = 2;  // 0 = Global, 1 = Trigger, 2 = Hold

    enum class LoopMode { Loop, OneShot };
    enum class TriggerMode { Global, Trigger, Hold };

    static constexpr int maxTracks = 32;         // tunable; no per-track params in v1 competing for id space, so this is just a sane ceiling, not an id-encoding constraint the way MixerProcessor::maxInputs is
    static constexpr int maxClipsPerTrack = 64;  // tunable, bounded like every other fixed-capacity snapshot in this codebase

    // Resolved, ready-to-render form of one clip — the caller (ProjectController's
    // sample cache) owns decoding sample files; this processor only ever touches
    // already-decoded buffers, the same split SamplerProcessor::setSample()
    // establishes between "decode" (message-thread, ProjectController) and
    // "play" (this class). `sampleBuffer` must outlive this processor for as
    // long as any snapshot slot might still reference it — see this class's
    // own "sample hand-off" DESIGN NOTE above.
    struct ResolvedClip
    {
        const juce::AudioBuffer<float>* sampleBuffer = nullptr;
        double sourceSampleRate = 44100.0;
        double startBeat = 0.0;            // position on the shared timeline
        double lengthBeats = 0.0;          // playback duration, timeline-relative
        double sourceOffsetSeconds = 0.0;  // trim-in: where playback starts within the source file
        StretchMode stretchMode = StretchMode::Natural;   // see this class's own "time-stretch state" DESIGN NOTE
        double stretchBpm = 0.0;           // 0.0 = unset/bypass — see GraphTypes.h's AudioLoopClipDescriptor comment

        // AudioLoop editor Tier 1 (gain/fade/mute) — appended after the
        // fields above rather than interleaved, so AudioLoopProcessorTests.cpp's
        // existing positional aggregate inits (`{ &source, sampleRate,
        // startBeat, lengthBeats, sourceOffsetSeconds }` and friends) keep
        // compiling unchanged, the trailing fields simply defaulting.
        // gainLinear is already converted from AudioLoopClipDescriptor::gainDb
        // by ProjectController::resolveAudioLoopTracks (message thread) —
        // this processor's own render path never calls pow()/
        // Decibels::decibelsToGain. Fade lengths/curves mirror
        // GraphTypes.h's AudioLoopClipDescriptor fields of the same name
        // exactly — see renderWindow()'s own fade-envelope comment for the
        // per-sample formula.
        double gainLinear = 1.0;
        bool muted = false;
        double fadeInBeats = 0.0;
        double fadeInCurve = 0.0;
        double fadeOutBeats = 0.0;
        double fadeOutCurve = 0.0;

        // 2^(pitchSemitones/12), converted once on the message thread by
        // ProjectController::resolveAudioLoopTracks. 1.0 = no transpose.
        double pitchRatio = 1.0;
    };

    struct ResolvedTrack
    {
        std::vector<ResolvedClip> clips;   // arbitrary order, not required sorted by startBeat

        // AudioLoop editor Tier 1 (per-track mute/solo): the RESOLVED
        // audibility, already folding mute+solo across every track on this
        // node into one flag — see GraphTypes.h's AudioLoopTrackDescriptor
        // comment and ProjectController::resolveAudioLoopTracks. This
        // processor never sees muted/soloed separately.
        bool audible = true;
    };

    AudioLoopProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread only — full rebuild-from-scratch, same
    // PianoRollProcessor::setPattern() "one call replaces everything"
    // contract, generalized one level deeper. Silently drops tracks/clips
    // past maxTracks/maxClipsPerTrack rather than asserting — same defensive
    // bound PatternSnapshot::maxNotes already establishes.
    void setTracks (const std::vector<ResolvedTrack>& tracks, double loopLengthBeats);

    // Bus-count callbacks — overridden so addBus(false)/removeBus(false) do
    // anything at all (both default to a hard "no" on juce::AudioProcessor).
    // Never called directly by this codebase; JUCE calls these itself from
    // inside addBus()/removeBus() — see GraphModel::addAudioLoopTrack/
    // removeAudioLoopTrack for the actual call sites.
    bool canAddBus (bool isInput) const override;
    bool canRemoveBus (bool isInput) const override;
    bool canApplyBusCountChange (bool isInput, bool isAddingBuses, BusProperties& outNewBusProperties) override;

    // Message-thread only. Appends one empty track to the last published
    // snapshot (copied forward from `lastPublished`) — called by GraphModel
    // immediately after addBus(false) succeeds, so this processor's own
    // snapshot track count and its live bus count are never observably out of
    // sync with each other from the audio thread's point of view (both
    // mutations happen while GraphModel has this processor suspended).
    void addTrackSlot();

    // Message-thread only. Removes the track at `trackIndex` (0-based) from
    // the last published snapshot, shifting every later track down one
    // slot — called by GraphModel immediately after removeBus(false)
    // succeeds. `trackIndex` must be the SAME logical index GraphModel is
    // simultaneously renumbering in NodeDescriptor::ports, since track
    // identity is array order (see GraphTypes.h's own comment on
    // AudioLoopTrackDescriptor). A no-op if `trackIndex` is out of range.
    void removeTrackSlot (int trackIndex);

    // Message-thread-safe poll of the current local beat position, normalized
    // to [0, 1) of loopLengthBeats, or -1 when nothing is currently audible
    // (matches every combination uniformly — see this class's own header
    // comment — so the UI never needs a mode-conditional derivation the way
    // it would if this were left to be computed client-side from
    // ppqPosition, the way PianoRollNode.tsx derives its own playhead: that
    // only works because PianoRoll is 100% transport-driven, and Trigger/
    // Hold/One-Shot here are transport-independent by design). Same "plain
    // audio-thread-written, message-thread-read atomic" readout contract
    // SamplerProcessor::getCurrentPlaybackFraction() already establishes.
    [[nodiscard]] float getCurrentPlaybackFraction() const noexcept
    {
        return currentPlaybackFraction.load (std::memory_order_relaxed);
    }

    // Arrangement panel (Audio Loop lanes): true while the node has a lane
    // in the arrangement. Overrides Loop Mode and Trigger Mode: the local
    // beat IS the song position, so every clip plays once at its own
    // startBeat while the transport plays, with no loop wrap, no One-Shot
    // pass and no MIDI trigger. loopLengthBeats is kept but unused. Set by
    // ProjectController::publishAudioLoopArrangementModes; never saved, the
    // lane is. Any thread may call it.
    void setArrangementMode (bool on) noexcept { arrangementModeValue.store (on, std::memory_order_relaxed); }
    [[nodiscard]] bool isArrangementMode() const noexcept { return arrangementModeValue.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Audio Loop"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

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
    struct ClipSnapshot
    {
        const juce::AudioBuffer<float>* sampleBuffer = nullptr;
        double sourceSampleRate = 44100.0;
        double startBeat = 0.0;
        double lengthBeats = 0.0;
        double sourceOffsetSeconds = 0.0;
        StretchMode stretchMode = StretchMode::Natural;
        double stretchBpm = 0.0;   // 0.0 = unset/bypass — see GraphTypes.h's AudioLoopClipDescriptor comment

        // Mirrors ResolvedClip's own Tier 1 fields — see that struct's
        // comment for why these are appended last.
        double gainLinear = 1.0;
        bool muted = false;
        double fadeInBeats = 0.0;
        double fadeInCurve = 0.0;
        double fadeOutBeats = 0.0;
        double fadeOutCurve = 0.0;
        double pitchRatio = 1.0;   // mirrors ResolvedClip::pitchRatio
    };

    struct TrackSnapshot
    {
        std::array<ClipSnapshot, (size_t) maxClipsPerTrack> clips {};
        int clipCount = 0;
        bool audible = true;   // mirrors ResolvedTrack::audible — see that field's own comment
    };

    struct LoopSnapshot
    {
        std::array<TrackSnapshot, (size_t) maxTracks> tracks {};
        int trackCount = 0;
        double loopLengthBeats = 16.0;
    };

    // One contiguous, gap-free span of this block during which the "local
    // beat" position is a simple linear function of the sample index — see
    // processBlock()'s own comment for why a block can need more than one of
    // these (a MIDI trigger/stop landing mid-block, or a Loop submode's
    // position wrapping past loopLengthBeats mid-block).
    struct RenderWindow
    {
        int sampleOffset = 0;
        int sampleCount = 0;
        bool audible = false;
        double beatStart = 0.0;   // local beat position at sampleOffset; only meaningful if audible
    };

    static constexpr int maxBreakpoints = 8;   // generous for one block's worth of live MIDI trigger/stop events
    static constexpr int maxWindows = 24;      // maxBreakpoints's worth of MIDI segments, each split at most once more for a loop-wrap/one-shot-finish crossing, plus edge slack

    // Heap-allocated via unique_ptr rather than a plain member — the SAME
    // "too big to live on the stack" reasoning stretchVoicePool's own
    // comment below already documents, now also true of this triple buffer:
    // AudioLoop editor Tier 1's six new ClipSnapshot fields push one
    // LoopSnapshot (32 tracks x 64 clips) to ~225KB, so three of them
    // inline would put ~675KB of this class alone on the stack. Confirmed
    // by actually running the test suite (not hypothetical, same as
    // stretchVoicePool's own history): AudioLoopProcessorTests.cpp's
    // runStretchBpmAloneChangesStretchTest declares two `AudioLoopProcessor`
    // locals in one function scope, which overflowed the default 1MB thread
    // stack once `slots` grew this pass (STATUS_STACK_OVERFLOW, not a wrong
    // value — so this had no chance of surfacing without actually running
    // the suite). Allocated once at construction, on the message thread;
    // the audio thread only ever dereferences the pointer, never
    // reallocates it — zero new RT-safety exposure.
    //
    // A TripleBuffer (exchange scheme, see its class comment). It replaced a
    // round-robin of three slots and one published index, which a fast burst
    // of edits could lap mid-read. Its write slot holds older data after
    // each publish, so the copy-forward edits (addTrackSlot/removeTrackSlot)
    // start from `lastPublished`, a message-thread-only copy of the newest
    // snapshot, never from a slot.
    std::unique_ptr<TripleBuffer<LoopSnapshot>> snapshots = std::make_unique<TripleBuffer<LoopSnapshot>>();
    std::unique_ptr<LoopSnapshot> lastPublished = std::make_unique<LoopSnapshot>();   // message-thread only

    void publish (const LoopSnapshot& snapshot);   // message-thread only — shared by setTracks()/addTrackSlot()/removeTrackSlot()

    std::atomic<uint32_t> loopModeValue { 0 };     // LoopMode's underlying value
    std::atomic<uint32_t> triggerModeValue { 0 };  // TriggerMode's underlying value
    std::atomic<bool> arrangementModeValue { false };

    // Global mode state — audio-thread only.
    bool wasPlayingLastBlock = false;
    double ppqAtPlayStart = 0.0;
    bool globalOneShotFinished = false;

    // Arrangement panel: a seek or loop wrap restarts a Global One-Shot pass
    // like a fresh Play, see buildGlobalWindows.
    PlayheadJumpDetector jumpDetector;

    // Audio thread, arrangement mode only: the song's tempo map while it
    // has tempo changes, for the duration of one renderWindow() call. An
    // unstretched clip then reads its source by real elapsed time since the
    // clip start, not by beats at the current tempo, so it plays straight
    // through a tempo point or ramp instead of jumping. Null otherwise.
    const TempoMap* arrangementTempoMap = nullptr;

    // Trigger/Hold mode state — audio-thread only.
    int64_t elapsedSamplesSinceTrigger = -1;   // -1 = never triggered (always silent); else counts up from the last note-on
    int heldNote = -1;                          // the single note governing Hold's note-off; -1 = none currently held
    bool triggerOneShotFinished = false;

    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    // Time-stretch state (time-stretch pass) — see this class's own
    // "time-stretch state" DESIGN NOTE above. Entirely audio-thread-only;
    // stretchVoicePool/pvFft/pvWindow are set up once (constructor/
    // prepareToPlay, message thread) and only ever read/mutated from
    // processBlock() after that. pvFft/pvWindow are shared read-only across
    // every voice's PhaseVocoderEngine rather than duplicated per voice —
    // see PhaseVocoderEngine's own class comment (AudioLoopStretch.h).
    // stretchScratchL/R are reused across every Wsola/PhaseVocoder clip
    // rendered within one processBlock call, one chunk at a time (see
    // stretchChunkSamples).
    //
    // Heap-allocated via unique_ptr rather than a plain member: at 16 voices
    // x ~100KB each (two OlaAccumulators plus FFT/window scratch per voice),
    // StretchVoicePool alone is well past a megabyte — embedding that inline
    // would make every AudioLoopProcessor that size too, including on the
    // STACK, and AudioLoopProcessorTests.cpp's own existing tests already
    // declare `AudioLoopProcessor proc;` as a plain local (a real crash
    // caught by actually running the new tests this pass added, not a
    // hypothetical) — this is normally allocated once at construction, on
    // the message thread, never on the audio thread.
    std::unique_ptr<StretchVoicePool> stretchVoicePool = std::make_unique<StretchVoicePool>();
    juce::dsp::FFT pvFft { PhaseVocoderEngine::fftOrder };
    std::array<float, (size_t) PhaseVocoderEngine::fftSize> pvWindow {};

    // The most output samples one stretch engine render() call is asked
    // for. Both engines synthesize into a fixed OlaAccumulator::capacity
    // (4096) frame and need a whole grain past the requested span to land
    // inside it: about n + hop + fftSize (PhaseVocoder) or n + hop +
    // grainLength (Wsola). Past ~1500 samples the last grain was cut off,
    // and past 4096 consume() left stale scratch in the output, so a large
    // device buffer dipped or garbled every block. renderWindow() splits
    // longer spans into chunks of this size, which also bounds the scratch
    // below whatever block size prepareToPlay promised.
    static constexpr int stretchChunkSamples = 1024;
    static_assert (stretchChunkSamples + PhaseVocoderEngine::hop + PhaseVocoderEngine::fftSize <= OlaAccumulator::capacity);
    std::array<float, (size_t) stretchChunkSamples> stretchScratchL {}, stretchScratchR {};

    // Builds this block's render windows for Global mode (both loop modes) —
    // see this class's own header comment for the formula each uses.
    int buildGlobalWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, LoopMode loopMode,
                            double loopLengthBeats, double ppqPosition, bool isPlayingNow,
                            double samplesPerBeat, int numSamples, bool jumped);

    // Builds this block's render windows for Trigger/Hold mode (both loop
    // modes), consuming `midi` to find trigger/stop breakpoints and updating
    // elapsedSamplesSinceTrigger/heldNote/triggerOneShotFinished as it goes.
    int buildTriggerWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, TriggerMode triggerMode,
                             LoopMode loopMode, double loopLengthBeats, const juce::MidiBuffer& midi,
                             double samplesPerBeat, double bpm, int numSamples);

    // Shared by buildGlobalWindows()'s Loop submode and buildTriggerWindows()'s
    // Loop submode: appends one or more audible windows covering
    // [sampleOffset, sampleOffset + sampleCount), whose local beat position
    // is `wrappedBeatStart` (already folded into [0, loopLengthBeats)) at
    // sampleOffset and advances linearly, wrapping back to 0 every time it
    // reaches loopLengthBeats — a loop this general shape (a `while`, not a
    // fixed two-window split) so an unusually short loopLengthBeats relative
    // to one block's beat span still renders correctly instead of only
    // handling a single wrap the way PianoRollProcessor's own two-window
    // split can get away with (a MIDI pattern loop is never shorter than a
    // block in practice; loopLengthBeats is user-authored and has no such
    // guarantee).
    void appendLoopWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, int& numWindows,
                            int sampleOffset, int sampleCount, double wrappedBeatStart,
                            double loopLengthBeats, double samplesPerBeat) const;

    // Renders every track/clip contribution active within `window` into
    // `buffer`'s master bus (0) and each track's own bus (1..trackCount),
    // adding into both — see this class's own "clip rendering" DESIGN NOTE.
    void renderWindow (juce::AudioBuffer<float>& buffer, const LoopSnapshot& snapshot,
                       const RenderWindow& window, double bpm);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioLoopProcessor)
};

} // namespace loom
