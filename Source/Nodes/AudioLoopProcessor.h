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
    Multitrack clip arranger, NodeKind::AudioLoop.
    Stereo master plus one stereo bus per track.
    Global follows transport. Trigger and Hold follow MIDI.

    DESIGN NOTE: buses are added live. Track state
    lives in snapshots, since only trailing buses drop.
    Never evict decoded buffers that clips borrow.
    DESIGN NOTE: stretch state sits outside snapshots,
    keyed by array position. A reset's first grain
    is quieter. Accepted.
*/
class AudioLoopProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t loopModeParamId = 1;     // 0 = Loop, 1 = One-Shot
    static constexpr uint32_t triggerModeParamId = 2;  // 0 = Global, 1 = Trigger, 2 = Hold

    enum class LoopMode { Loop, OneShot };
    enum class TriggerMode { Global, Trigger, Hold };

    static constexpr int maxTracks = 32;         // tunable ceiling
    static constexpr int maxClipsPerTrack = 64;  // tunable ceiling

    // Decoded by the caller. `sampleBuffer` must outlive
    // every snapshot slot referencing it.
    struct ResolvedClip
    {
        const juce::AudioBuffer<float>* sampleBuffer = nullptr;
        double sourceSampleRate = 44100.0;
        double startBeat = 0.0;            // on the shared timeline
        double lengthBeats = 0.0;          // timeline duration
        double sourceOffsetSeconds = 0.0;  // trim-in within the source
        StretchMode stretchMode = StretchMode::Natural;
        double stretchBpm = 0.0;           // 0.0 = unset, bypass

        // Appended last, so positional test inits compile.
        // Gain arrives linear: no pow() on audio thread.
        double gainLinear = 1.0;
        bool muted = false;
        double fadeInBeats = 0.0;
        double fadeInCurve = 0.0;
        double fadeOutBeats = 0.0;
        double fadeOutCurve = 0.0;

        // 2^(semitones/12). 1.0 = no transpose.
        double pitchRatio = 1.0;
    };

    struct ResolvedTrack
    {
        std::vector<ResolvedClip> clips;   // any order

        // Mute and solo already resolved.
        bool audible = true;
    };

    AudioLoopProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. Replaces everything.
    // Silently drops past maxTracks or maxClipsPerTrack.
    void setTracks (const std::vector<ResolvedTrack>& tracks, double loopLengthBeats);

    // JUCE calls these from addBus() and removeBus().
    // Both default to refusing.
    bool canAddBus (bool isInput) const override;
    bool canRemoveBus (bool isInput) const override;
    bool canApplyBusCountChange (bool isInput, bool isAddingBuses, BusProperties& outNewBusProperties) override;

    // Message thread. GraphModel calls after addBus(false),
    // while this processor is suspended.
    void addTrackSlot();

    // Message thread. Call after removeBus(false).
    // Later tracks shift down. No-op out of range.
    void removeTrackSlot (int trackIndex);

    // Beat position in [0, 1), or -1 if silent.
    // Atomic readout. The UI can't derive it.
    [[nodiscard]] float getCurrentPlaybackFraction() const noexcept
    {
        return currentPlaybackFraction.load (std::memory_order_relaxed);
    }

    // Local beat becomes song position, overriding both modes.
    // Never saved. Any thread may call it.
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
        double stretchBpm = 0.0;   // 0.0 = unset, bypass

        // See ResolvedClip.
        double gainLinear = 1.0;
        bool muted = false;
        double fadeInBeats = 0.0;
        double fadeInCurve = 0.0;
        double fadeOutBeats = 0.0;
        double fadeOutCurve = 0.0;
        double pitchRatio = 1.0;   // see ResolvedClip
    };

    struct TrackSnapshot
    {
        std::array<ClipSnapshot, (size_t) maxClipsPerTrack> clips {};
        int clipCount = 0;
        bool audible = true;   // see ResolvedTrack
    };

    struct LoopSnapshot
    {
        std::array<TrackSnapshot, (size_t) maxTracks> tracks {};
        int trackCount = 0;
        double loopLengthBeats = 16.0;
    };

    // Span where local beat is linear in samples.
    struct RenderWindow
    {
        int sampleOffset = 0;
        int sampleCount = 0;
        bool audible = false;
        double beatStart = 0.0;   // beat at sampleOffset, if audible
    };

    static constexpr int maxBreakpoints = 8;   // MIDI events per block.
    static constexpr int maxWindows = 24;      // split segments plus slack.

    // On the heap: ~225KB per snapshot overflows stacks.
    // Copy-forward edits start from `lastPublished`, never slots.
    std::unique_ptr<TripleBuffer<LoopSnapshot>> snapshots = std::make_unique<TripleBuffer<LoopSnapshot>>();
    std::unique_ptr<LoopSnapshot> lastPublished = std::make_unique<LoopSnapshot>();   // message thread only

    void publish (const LoopSnapshot& snapshot);   // message thread only

    std::atomic<uint32_t> loopModeValue { 0 };     // a LoopMode
    std::atomic<uint32_t> triggerModeValue { 0 };  // a TriggerMode
    std::atomic<bool> arrangementModeValue { false };

    // Global mode, audio thread only.
    bool wasPlayingLastBlock = false;
    double ppqAtPlayStart = 0.0;
    bool globalOneShotFinished = false;

    // Jumps restart a One-Shot pass.
    PlayheadJumpDetector jumpDetector;

    // Set only during renderWindow() in arrangement mode.
    // Null without tempo changes.
    const TempoMap* arrangementTempoMap = nullptr;

    // Trigger and Hold state, audio thread only.
    int64_t elapsedSamplesSinceTrigger = -1;   // -1: never triggered.
    int heldNote = -1;                          // governs Hold release.
    bool triggerOneShotFinished = false;

    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    // Audio thread only after setup. FFT and window shared.
    // Pool is on the heap: over 1MB overflows stacks.
    std::unique_ptr<StretchVoicePool> stretchVoicePool = std::make_unique<StretchVoicePool>();
    juce::dsp::FFT pvFft { PhaseVocoderEngine::fftOrder };
    std::array<float, (size_t) PhaseVocoderEngine::fftSize> pvWindow {};

    // Max samples per stretch render() call. Longer spans
    // truncate grains in the 4096-sample OLA frame.
    static constexpr int stretchChunkSamples = 1024;
    static_assert (stretchChunkSamples + PhaseVocoderEngine::hop + PhaseVocoderEngine::fftSize <= OlaAccumulator::capacity);
    std::array<float, (size_t) stretchChunkSamples> stretchScratchL {}, stretchScratchR {};

    // Global mode windows, both loop modes.
    int buildGlobalWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, LoopMode loopMode,
                            double loopLengthBeats, double ppqPosition, bool isPlayingNow,
                            double samplesPerBeat, int numSamples, bool jumped);

    // Trigger and Hold windows, consuming `midi`.
    int buildTriggerWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, TriggerMode triggerMode,
                             LoopMode loopMode, double loopLengthBeats, const juce::MidiBuffer& midi,
                             double samplesPerBeat, double bpm, int numSamples);

    // Appends windows for a looping span, wrapping repeatedly.
    // The loop may be shorter than a block.
    void appendLoopWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, int& numWindows,
                            int sampleOffset, int sampleCount, double wrappedBeatStart,
                            double loopLengthBeats, double samplesPerBeat) const;

    // Adds the window's clips into master and track buses.
    void renderWindow (juce::AudioBuffer<float>& buffer, const LoopSnapshot& snapshot,
                       const RenderWindow& window, double bpm);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioLoopProcessor)
};

} // namespace loom
