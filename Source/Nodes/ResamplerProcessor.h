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
    Captures a chain and replays it one-shot.
    Two graph nodes keep feedback acyclic.

    DESIGN NOTE: no ordering connection, deliberately.
    DESIGN NOTE: both get every param write,
    so ids must stay disjoint.
*/
struct ResamplerState
{
    // Set for a whole capture session, so playback mutes.
    // Relaxed: one block of skew is harmless.
    std::atomic<bool> captureActive { false };
};

class ResamplerCaptureProcessor final : public juce::AudioProcessor, public ParameterizedNode,
                                         public render::RenderOrderingGroup
{
public:
    // Orders the pair serially, for deterministic output.
    const void* getRenderOrderingGroup() const noexcept override { return state.get(); }

    static constexpr uint32_t armParamId = 1;
    static constexpr uint32_t inputGainParamId = 2;    // dB, -24..+24

    // Id 3, the old Snap, stays unused.

    static constexpr uint32_t lengthParamId = 8;        // beats, 0 Free
    static constexpr double maxLengthBeats = 64.0;
    static constexpr double lengthStepBeats = 0.25;

    static constexpr float preRollSeconds = 0.5f;

    // Drain deadline, not a capture limit.
    static constexpr int maxRecordSeconds = 120;

    static constexpr int maxWaveformBuckets = 2048;

    // Fixed width per segment. Free uses ~12Hz.
    static constexpr int waveformBucketsPerSegment = 256;

    // Far more headroom than needed.
    static constexpr int maxQueuedCaptureEvents = 64;

    explicit ResamplerCaptureProcessor (std::shared_ptr<ResamplerState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == inputGainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Audio writes, message reads.
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isCapturing() const noexcept { return capturing.load (std::memory_order_relaxed); }
    [[nodiscard]] bool didOverrun() const noexcept { return overran.load (std::memory_order_relaxed); }
    [[nodiscard]] double getElapsedCaptureBeats() const noexcept;

    // Segment length in beats, 0 for Free or idle.
    // Latched per segment.
    [[nodiscard]] double getCaptureLimitBeats() const noexcept
    {
        return captureLimitBeats.load (std::memory_order_relaxed);
    }
    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Publish-by-count, as in RecorderProcessor.
    // 2048 buckets outlast any capture.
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

    // Markers into the ring, never audio.
    // Indices are absolute samples.
    struct CaptureEvent
    {
        enum class Type
        {
            SessionStart,   // preRollAbs, startAbs, sourceBpm valid
            Segment,        // [startAbs, endAbs)
            SessionEnd      // only endAbs valid
        };

        Type type = Type::Segment;
        juce::int64 startAbs = 0;
        juce::int64 endAbs = 0;

        // SessionStart only.
        juce::int64 preRollAbs = 0;

        double sourceBpm = 0.0;
        double lengthBeats = 0.0;
    };

    // Message thread. Lossless AbstractFifo queue.
    [[nodiscard]] std::vector<CaptureEvent> drainEvents();

    // Samples below this are safely readable.
    [[nodiscard]] juce::int64 getTotalSamplesWritten() const noexcept
    {
        return totalSamplesWritten.load (std::memory_order_acquire);
    }

    // Message thread. False if lapped or unwritten.
    [[nodiscard]] bool readRange (juce::int64 fromAbs, int numSamples, juce::AudioBuffer<float>& dest) const;

    // Message thread. The drain fell behind; audio was lost.
    void reportDrainOverrun() noexcept { overran.store (true, std::memory_order_relaxed); }

    // Message-thread readout.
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
    std::atomic<bool> capturing { false };   // true for a whole session
    std::atomic<bool> overran { false };
    std::atomic<double> lengthSetting { 0.0 };   // beats, 0 = Free
    std::atomic<double> captureLimitBeats { 0.0 };   // running segment's length
    ModulatableParam inputGain { 1.0f };     // linear

    // --- continuous ring, written every block -----
    juce::AudioBuffer<float> captureRing;    // sized once in prepareToPlay, never reallocated
    int ringCapacitySamples = 1;
    int ringWritePos = 0;

    // Released after ring writes, pairing with readRange().
    std::atomic<juce::int64> totalSamplesWritten { 0 };

    // Older indices became unreadable on reallocation.
    juce::int64 ringValidFromAbs = 0;

    // --- audio-thread session state ---
    bool sessionActive = false;
    PlayheadJumpDetector jumpDetector;   // a jump cuts the segment
    juce::int64 segmentStartAbs = 0;         // current segment's musical start
    double sessionSourceBpm = 120.0;
    double segmentLengthBeats = 0.0;         // 0 = Free, latched

    // --- audio -> message event queue ---
    juce::AbstractFifo eventFifo { maxQueuedCaptureEvents };
    std::array<CaptureEvent, (size_t) maxQueuedCaptureEvents> eventSlots {};

    void pushEvent (const CaptureEvent& event) noexcept;

    juce::AudioBuffer<float> captureScratch;  // gained stereo input.
    std::vector<float> gainRampScratch;       // sized once.

    double currentSampleRate = 44100.0;

    // Beats into the current segment, for progress.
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

    // Restarts the waveform with buckets spanning `lengthBeats`.
    void beginWaveformSegment (double lengthBeats, double bpm) noexcept;

    // Folds [from, to) into buckets, split at cuts.
    void accumulateWaveform (int from, int to) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplerCaptureProcessor)
};

class ResamplerPlaybackProcessor final : public juce::AudioProcessor, public ParameterizedNode,
                                         public render::RenderOrderingGroup
{
public:
    // Orders the pair serially, for deterministic output.
    const void* getRenderOrderingGroup() const noexcept override { return state.get(); }

    static constexpr uint32_t playGainParamId = 4;      // dB, -60..+12
    static constexpr uint32_t startOffsetParamId = 5;   // ms, bipolar -500..+500
    static constexpr uint32_t loopParamId = 6;
    static constexpr uint32_t sectionParamId = 7;       // display and MIDI Learn only

    explicit ResamplerPlaybackProcessor (std::shared_ptr<ResamplerState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == playGainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. An empty buffer means none selected.
    void setSection (juce::AudioBuffer<float> buffer, double preRollSeconds, double sourceSampleRate);

    // Message thread. Not a param: auditions mustn't
    // enter ProjectState or undo.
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

    // DeclickOut with pendingRestart makes retriggers click-free.
    enum class Phase { Idle, DeclickIn, Playing, DeclickOut };
    Phase phase = Phase::Idle;
    double position = 0.0;
    double pendingRestartPosition = 0.0;
    float declickGain = 0.0f;
    bool pendingRestart = false;
    int declickSamples = 1;

    // DESIGN NOTE: a new section isn't claimed while sounding.
    // The voice ramps out, claims, ramps in.
    // sectionPending is cleared before claiming.
    static constexpr double sectionSwitchSeconds = 0.005;
    std::atomic<bool> sectionPending { false };
    bool switchingSection = false;      // audio only: ramping out
    bool restartAfterSwitch = false;    // audio only: ramp in once claimed
    float rampStep = 1.0f;              // audio only: declick per sample

    // Message writes, audio detects the rising edge.
    std::atomic<bool> uiTriggerDown { false };
    bool uiTriggerWasDown = false;   // audio-thread-only edge detector

    // Detects capture starting, to declick once.
    bool captureWasRunning = false;

    ModulatableParam playGain { 0.8f };
    std::vector<float> gainRampScratch;   // dB->linear scratch for setParamValueRamp
    std::atomic<float> startOffsetMs { 0.0f };
    std::atomic<bool> loopEnabled { false };
    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    void startVoice (double startPositionSamples);
    void stopVoice();

    // Audio thread. True when a new section arrived.
    bool claimLatestSection() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ResamplerPlaybackProcessor)
};

} // namespace loom
