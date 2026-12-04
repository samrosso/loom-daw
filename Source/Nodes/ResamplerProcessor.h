#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "../Graph/Render/RenderOrderingGroup.h"
#include "../Graph/TripleBuffer.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Resampler node design (the removed spec 2026-09-01-resampler-node-design (git history)): "capture this chain's own output, play it back as a one-shot
    while the transport keeps running." Backed by TWO real
    AudioProcessorGraph nodes — ResamplerCaptureProcessor (a pure sink: audio
    in, no audio out) and ResamplerPlaybackProcessor (a pure source: no
    audio in, one stereo audio out, one MIDI "Trigger In") — following
    FeedbackDelayProcessor.h's established split exactly, for the identical
    reason: neither half's audio output depends on the other's audio input
    even transitively, so a real feedback loop wired through this node
    stays genuinely acyclic at the AudioProcessorGraph level — see
    GraphModel::addLiveResamplerNode and GraphTypes.h's
    nodeKindBreaksFeedbackCycle().

    DESIGN NOTE, no ordering connection: FeedbackDelay's tap/capture pair
    needs a real (eventless) MIDI connection purely so JUCE's scheduler
    always runs the tap before the capture within one processBlock() call,
    since the two genuinely exchange a buffer every block. Capture and
    playback here never do — a captured segment only becomes playable
    after the message thread finalizes it (see ResamplerCaptureProcessor::
    drainEvents/readRange and ProjectController's own drain step), so the
    two processors never exchange AUDIO within a single processBlock() call
    and their relative render order is irrelevant. (ResamplerState::
    captureActive is read across the two in one render, but it is a plain
    relaxed flag whose one-block skew is harmless — see its own comment.) GraphModel::
    addLiveResamplerNode deliberately adds no such connection — do not
    "fix" that by adding one.

    DESIGN NOTE, capture/playback param ids share one NodeDescriptor: unlike
    FeedbackDelay (no params at all), both halves here implement
    ParameterizedNode and both receive every setParamValue() call
    GraphModel::setParam dispatches for this node (see that method's own
    Resampler branch) — each processor's switch/if-chain silently ignores
    an id it doesn't own, the same "unknown id is a no-op" contract every
    ParameterizedNode already follows (§2.3), so this only works because
    the two processors' param id ranges are kept disjoint (capture: 1, 2
    and 8, playback: 4-7) rather than each restarting at 1.
*/
struct ResamplerState
{
    // Capture and playback still never exchange audio directly (see this
    // file's class comment above) — unlike FeedbackDelayState, there is no
    // per-block buffer hand-off here. This is the one genuinely
    // cross-processor concern the struct was left in place for.
    //
    // The node exists to sit inside a feedback path, so a voice sounding
    // while a capture runs would be recording itself. The capture half sets
    // this true for the whole of a capture session; the playback half
    // refuses to start a voice while it is true and declicks out any voice
    // already sounding. Written by the audio thread from the capture
    // processor's block and read by the audio thread from the playback
    // processor's block — the two run in the same graph render, in an
    // unspecified order (see this file's "no ordering connection" note), so
    // this is a plain relaxed atomic and a one-block skew either way is
    // both possible and harmless.
    std::atomic<bool> captureActive { false };
};

class ResamplerCaptureProcessor final : public juce::AudioProcessor, public ParameterizedNode,
                                         public render::RenderOrderingGroup
{
public:
    // Parallel graph render, audit item A1: capture and playback share
    // captureActive with no connection between them, so the plan orders
    // the pair by serial position, keeping output thread-count independent.
    const void* getRenderOrderingGroup() const noexcept override { return state.get(); }

    static constexpr uint32_t armParamId = 1;
    static constexpr uint32_t inputGainParamId = 2;    // dB, -24..+24

    // Id 3 was `Snap` (which grid boundary a capture began on). The
    // length-slicing rework removed it outright: material is auto-cut at the
    // next Length boundary regardless, so snapping the START is pointless -
    // you record whenever, the partial head becomes segment 1, and every
    // segment after it is boundary-aligned for free. See
    // the removed spec 2026-09-02-resampler-length-slicing-design (git history).
    // The id is left unused rather than recycled so an old project's stored
    // value can never be reinterpreted as some other param's.

    static constexpr uint32_t lengthParamId = 8;        // stepped: 0=Free 1=1 Bar 2=2 Bars 3=4 Bars 4=8 Bars 5=16 Bars
    static constexpr int lengthChoiceCount = 6;

    static constexpr float preRollSeconds = 0.5f;

    // Ring capacity. NOT a capture-length ceiling any more (the rework's
    // continuous ring has no per-take buffer): this is the message thread's
    // own drain deadline - how far behind the audio thread it may fall
    // before recorded audio is genuinely lost. At the existing 30Hz tick
    // that is never remotely close, which is why `overran` now means a real
    // fault rather than a normal end-of-take.
    static constexpr int maxRecordSeconds = 120;

    static constexpr int maxWaveformBuckets = 2048;

    // One segment fills exactly this many waveform buckets, whatever the
    // Length and tempo - which is what makes the node's waveform box a
    // fixed, segment-length-based canvas the live capture draws across and
    // over the previous segment's drawing, rather than a strip scrolling at
    // a rate unrelated to the music. Length = Free has no length to
    // normalise against and keeps the old fixed ~12Hz bucket rate instead.
    static constexpr int waveformBucketsPerSegment = 256;

    // Capacity of the audio->message capture event queue below. A segment
    // boundary at the shortest Length (1 bar) and an implausible 300bpm is
    // still only ~4 events/second against a 30Hz drain, so this is orders of
    // magnitude of headroom, not a tuned figure.
    static constexpr int maxQueuedCaptureEvents = 64;

    explicit ResamplerCaptureProcessor (std::shared_ptr<ResamplerState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // UI/message-thread readouts — same single-writer(audio)/single-reader
    // (message thread) atomic contract every other node's meter/state
    // readout in this codebase already uses.
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isCapturing() const noexcept { return capturing.load (std::memory_order_relaxed); }
    [[nodiscard]] bool didOverrun() const noexcept { return overran.load (std::memory_order_relaxed); }
    [[nodiscard]] double getElapsedCaptureBeats() const noexcept;

    // Musical length of the segment currently being recorded, in beats, or
    // 0 for "Free" (no cutting) and whenever no session is running — read by
    // the UI so the waveform box knows how wide one segment is and a capture
    // in flight can draw a real progress bar across it. Latched per SEGMENT
    // at its own start edge, so changing Length mid-session never moves the
    // running segment's finish line; it applies from the next cut onward.
    [[nodiscard]] double getCaptureLimitBeats() const noexcept
    {
        return captureLimitBeats.load (std::memory_order_relaxed);
    }
    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Live waveform — identical publish-by-count contract to
    // RecorderProcessor's own "live waveform hand-off" DESIGN NOTE (see
    // that header): audio thread only ever appends a finished bucket past
    // the last one it published, count published with memory_order_release
    // strictly after the bucket data is written, read with
    // memory_order_acquire. maxWaveformBuckets is 2048, not Recorder's
    // 45000: at the same 12Hz bucket rate that covers ~170s, comfortably
    // past this node's own 120s capture ceiling, so a capture can never
    // outrun its own waveform.
    struct WaveformBucket { float minPeak = 0.0f; float maxPeak = 0.0f; };

    struct WaveformDelta
    {
        std::vector<float> minPeaks;
        std::vector<float> maxPeaks;
        int count = 0;
        int generation = 0;
    };

    [[nodiscard]] WaveformDelta getWaveformSince (int sinceCount) const;
    [[nodiscard]] int getWaveformBucketCount() const noexcept { return waveformBucketCount.load (std::memory_order_acquire); }
    [[nodiscard]] int getWaveformGeneration() const noexcept { return waveformGeneration.load (std::memory_order_acquire); }

    // What the audio thread reports to the message thread. These are
    // markers into the continuous ring, never audio: the audio itself is
    // pulled separately by readRange() below, so a segment boundary costs
    // one small POD push rather than a buffer copy on the audio thread.
    //
    // Every index is ABSOLUTE - counted in samples since prepareToPlay, the
    // same clock getTotalSamplesWritten() reports - so an event stays
    // meaningful no matter where the ring's write head happens to be by the
    // time the message thread reads it.
    struct CaptureEvent
    {
        enum class Type
        {
            SessionStart,   // a capture session began; only preRollAbs/startAbs/sourceBpm are meaningful
            Segment,        // one finished segment, [startAbs, endAbs)
            SessionEnd      // the session finished; only endAbs is meaningful
        };

        Type type = Type::Segment;
        juce::int64 startAbs = 0;
        juce::int64 endAbs = 0;

        // Earliest sample this session's file may reach back to, i.e. the
        // start of the pre-roll sitting in front of startAbs. Meaningful on
        // SessionStart only.
        juce::int64 preRollAbs = 0;

        double sourceBpm = 0.0;
        double lengthBeats = 0.0;
    };

    // Message-thread-only. Pops everything the audio thread has queued since
    // the last call. Allocation here is fine (message thread); the audio
    // thread's own push side is a juce::AbstractFifo write and allocates
    // nothing - the same lock-free primitive MidiControllerHub uses, chosen
    // for the same reason: these events are a lossless stream that must not
    // supersede each other the way a triple-buffered value may.
    [[nodiscard]] std::vector<CaptureEvent> drainEvents();

    // Absolute sample count written into the ring since prepareToPlay.
    // Acquire-loaded: everything below this index is safely readable by
    // readRange() below.
    [[nodiscard]] juce::int64 getTotalSamplesWritten() const noexcept
    {
        return totalSamplesWritten.load (std::memory_order_acquire);
    }

    // Message-thread-only copy of [fromAbs, fromAbs + numSamples) out of the
    // ring into `dest` (resized to stereo x numSamples). Returns false, and
    // leaves dest untouched, if that range has already been lapped by the
    // audio thread's write head or has not been written yet - the caller
    // treats that as genuinely lost audio and reports it via
    // reportDrainOverrun() below.
    [[nodiscard]] bool readRange (juce::int64 fromAbs, int numSamples, juce::AudioBuffer<float>& dest) const;

    // Message-thread-only. Raises the same `overran` flag the UI already
    // reads, for the one failure this design can still have: the drain fell
    // more than maxRecordSeconds behind and the ring lapped. Cleared by the
    // audio thread at the next session start.
    void reportDrainOverrun() noexcept { overran.store (true, std::memory_order_relaxed); }

    // Message-thread readout for ProjectController's own WAV-write step
    // (drainCompletedSection's audio is captured at whatever rate the live
    // engine was running at) — same plain-double, no-atomic-needed
    // precedent RecorderProcessor's own currentSampleRate field already
    // establishes for a message-thread reader.
    [[nodiscard]] double getSampleRate() const noexcept { return currentSampleRate; }

    const juce::String getName() const override { return "Resampler (capture)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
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
    std::shared_ptr<ResamplerState> state;

    std::atomic<bool> armed { false };
    std::atomic<bool> capturing { false };   // true for the whole of a capture session
    std::atomic<bool> overran { false };
    std::atomic<int> lengthChoice { 0 };     // 0 = Free; see lengthParamId above
    std::atomic<double> captureLimitBeats { 0.0 };   // UI readout of the running segment's own length
    ModulatableParam inputGain { 1.0f };     // linear, derived from the dB param at setParamValue time

    // --- the continuous ring (see the .cpp's own "continuous ring" DESIGN
    // NOTE) ---
    //
    // Written on EVERY block, capture running or not. That is what makes the
    // pre-roll free: it is simply the part of the ring behind the session
    // start, so a section's preRollSeconds is a look-back allowance rather
    // than a head that had to be copied anywhere, and segment N's pre-roll
    // is literally segment N-1's tail, already sitting there.
    juce::AudioBuffer<float> captureRing;    // sized once in prepareToPlay, never reallocated
    int ringCapacitySamples = 1;
    int ringWritePos = 0;

    // Published with release AFTER this block's ring writes; readRange()'s
    // matching acquire load is what makes the message thread's copy safe.
    std::atomic<juce::int64> totalSamplesWritten { 0 };

    // Nothing before this index is readable out of the ring, whatever the
    // ring's own capacity says. Moved forward only when the ring is
    // reallocated (a sample-rate change), which invalidates everything it
    // held - see prepareToPlay's own note on the absolute clock surviving.
    juce::int64 ringValidFromAbs = 0;

    // --- audio-thread-only session/segment state ---
    bool sessionActive = false;
    PlayheadJumpDetector jumpDetector;   // arrangement panel: a jump cuts the running segment
    juce::int64 segmentStartAbs = 0;         // current segment's musical start
    double sessionSourceBpm = 120.0;
    double segmentLengthBeats = 0.0;         // 0 = Free; latched per segment at its own start

    // --- audio -> message event queue ---
    juce::AbstractFifo eventFifo { maxQueuedCaptureEvents };
    std::array<CaptureEvent, (size_t) maxQueuedCaptureEvents> eventSlots {};

    void pushEvent (const CaptureEvent& event) noexcept;

    juce::AudioBuffer<float> captureScratch;  // gain-applied stereo copy of this block's input
    std::vector<float> gainRampScratch;       // dB->linear scratch for setParamValueRamp, sized once in prepareToPlay

    double currentSampleRate = 44100.0;

    // How far into the CURRENT segment the capture has got, in beats -
    // paired with captureLimitBeats above so the node can draw a real
    // progress bar across its own segment-length-wide waveform box.
    std::atomic<double> segmentElapsedBeats { 0.0 };

    float peakDecayCoeff = 0.0f;
    float rmsSmoothingCoeff = 0.0f;
    std::atomic<float> peakLevel { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };

    std::array<WaveformBucket, maxWaveformBuckets> waveformBuckets {};
    std::atomic<int> waveformBucketCount { 0 };
    std::atomic<int> waveformGeneration { 0 };
    int waveformSamplesPerBucket = 1;
    float waveformAccumMin = 0.0f;
    float waveformAccumMax = 0.0f;
    int waveformAccumSamples = 0;

    // Restarts the live waveform for a new segment and re-derives the bucket
    // rate so exactly waveformBucketsPerSegment buckets span `lengthBeats`
    // (or the fixed ~12Hz fallback when that is 0, i.e. Length = Free).
    void beginWaveformSegment (double lengthBeats, double bpm) noexcept;

    // Folds captureScratch[from, to) into the live waveform buckets. Split
    // out so a Length boundary landing mid-block can accumulate the two
    // sides into their own segments rather than smearing across the cut.
    void accumulateWaveform (int from, int to) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplerCaptureProcessor)
};

class ResamplerPlaybackProcessor final : public juce::AudioProcessor, public ParameterizedNode,
                                         public render::RenderOrderingGroup
{
public:
    // Parallel graph render, audit item A1: capture and playback share
    // captureActive with no connection between them, so the plan orders
    // the pair by serial position, keeping output thread-count independent.
    const void* getRenderOrderingGroup() const noexcept override { return state.get(); }

    static constexpr uint32_t playGainParamId = 4;      // dB, -60..+12
    static constexpr uint32_t startOffsetParamId = 5;   // ms, bipolar -500..+500
    static constexpr uint32_t loopParamId = 6;
    static constexpr uint32_t sectionParamId = 7;       // stepped, display/MIDI-Learn only - see class comment

    explicit ResamplerPlaybackProcessor (std::shared_ptr<ResamplerState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only, mirrors SamplerProcessor::setSample's exact
    // TripleBuffer hand-off. Called by ProjectController whenever the selected
    // section changes or a capture is freshly finalized. An empty
    // (0-sample) `buffer` is a valid "nothing selected" publish.
    void setSection (juce::AudioBuffer<float> buffer, double preRollSeconds, double sourceSampleRate);

    // Message-thread-only trigger, bypassing the param system entirely —
    // the node's Trigger button is deliberately NOT a param (see the design
    // spec's "Playback" section): auditioning must never enter
    // ProjectState, cost an undo step, or replay on project load. Mirrors a
    // real MIDI note-on (on=true) / note-off (on=false, ignored — see class
    // comment) arriving on Trigger In, so a UI button drives the exact same
    // path a real note would.
    void triggerFromUi (bool on);

    [[nodiscard]] float getCurrentPlaybackFraction() const noexcept
    {
        return currentPlaybackFraction.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return "Resampler (playback)"; }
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
    std::shared_ptr<ResamplerState> state;

    struct SectionSlot
    {
        juce::AudioBuffer<float> buffer;   // 0 samples = "nothing loaded"
        double preRollSeconds = 0.0;
        double sourceSampleRate = 44100.0;
    };

    TripleBuffer<SectionSlot> sections;   // message thread writes, audio thread reads

    // Declick-wrapped one-shot voice — see .cpp's own "voice state machine"
    // DESIGN NOTE. DeclickOut with pendingRestart set is what makes a
    // retrigger click-free without layering a second voice.
    enum class Phase { Idle, DeclickIn, Playing, DeclickOut };
    Phase phase = Phase::Idle;
    double position = 0.0;
    double pendingRestartPosition = 0.0;
    float declickGain = 0.0f;
    bool pendingRestart = false;
    int declickSamples = 1;

    // DESIGN NOTE, section switch while a voice plays: the user chose to
    // restart the voice at the new section's start rather than cut it. The
    // old buffer is only safe to read while it is still this side's read
    // slot, so a new publish is NOT claimed while a voice sounds: the voice
    // first ramps out over sectionSwitchSeconds reading the old section,
    // then the latest slot is claimed (mid-block if need be) and the voice
    // ramps back in from the new section's start. setSection() raises
    // `sectionPending` after it publishes; the audio thread clears it just
    // before it claims, so a publish racing the claim is never missed.
    static constexpr double sectionSwitchSeconds = 0.005;
    std::atomic<bool> sectionPending { false };
    bool switchingSection = false;      // audio-thread only: ramping out for a pending section
    bool restartAfterSwitch = false;    // audio-thread only: ramp the new section in once claimed
    float rampStep = 1.0f;              // audio-thread only: declick gain change per sample

    // UI trigger hand-off — message thread writes, audio thread edge-
    // detects (rising edge = fire), the same plain-atomic-level-signal
    // shape ButtonMacroButtonProcessor::setDown/down already establishes
    // for an equivalent "message-thread gesture must reach audio-thread
    // voice state" case.
    std::atomic<bool> uiTriggerDown { false };
    bool uiTriggerWasDown = false;   // audio-thread-only edge detector

    // Audio-thread-only edge detector on ResamplerState::captureActive, so
    // a voice already sounding when a capture begins is declicked out once,
    // on that edge, rather than re-stopped every block. See the .cpp's own
    // "playback is muted for the whole of a capture session" DESIGN NOTE.
    bool captureWasRunning = false;

    ModulatableParam playGain { 0.8f };
    std::vector<float> gainRampScratch;   // dB->linear scratch for setParamValueRamp
    std::atomic<float> startOffsetMs { 0.0f };
    std::atomic<bool> loopEnabled { false };
    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    void startVoice (double startPositionSamples);
    void stopVoice();

    // Audio thread: claims the newest published section, clearing
    // `sectionPending` first. Returns true when it was a new one.
    bool claimLatestSection() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplerPlaybackProcessor)
};

} // namespace loom
