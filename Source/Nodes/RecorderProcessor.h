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
    Passthrough WAV recorder, NodeKind::Recorder.
    No disk work on the audio thread.

    DESIGN NOTE: writers are prepared early.
    Two atomics hand them over.
    DESIGN NOTE: setParamValue never opens files.
    DESIGN NOTE: Input Gain affects only the file.
    DESIGN NOTE: take numbers scan the folder.
    DESIGN NOTE: buckets publish by count.
    DESIGN NOTE: take history is session-only.
*/
class RecorderProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;
    static constexpr uint32_t monitorParamId = 2;
    static constexpr uint32_t inputGainParamId = 3;
    // dB.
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
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == inputGainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Opens a take; no-op if prepared.
    // False and logged on failure.
    bool armAndPrepare (const juce::File& folder);

    // Message thread. Reclaims the writer, waiting briefly.
    // Never touches `armed`.
    void finalizeActiveTake();

    // Message thread. Call before arming.
    void requestStartAtNextBar() noexcept { barStart.request(); }

    // Message-thread-safe readouts.
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isWaitingForBar() const noexcept { return barStart.isPending(); }
    [[nodiscard]] double getElapsedRecordSeconds() const noexcept;
    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Combined across both channels.
    struct WaveformBucket
    {
        float minPeak = 0.0f;
        float maxPeak = 0.0f;
    };
    static constexpr int maxWaveformBuckets = 45000;   // ~62 minutes at 12Hz

    struct WaveformDelta
    {
        std::vector<float> minPeaks;
        std::vector<float> maxPeaks;
        int count = 0;
        int generation = 0;
    };

    // Message thread. Buckets published after `sinceCount`.
    [[nodiscard]] WaveformDelta getWaveformSince (int sinceCount) const;

    [[nodiscard]] int getWaveformBucketCount() const noexcept { return waveformBucketCount.load (std::memory_order_acquire); }
    [[nodiscard]] int getWaveformGeneration() const noexcept { return waveformGeneration.load (std::memory_order_acquire); }

    // Take history, see this class's own "take history" DESIGN NOTE.
    struct TakeRecord
    {
        juce::File file;
        juce::String fileName;
        double durationSeconds = 0.0;
        juce::int64 sizeBytes = 0;
        juce::Time recordedAt;
        int bitDepth = 16;   // the take's ACTUAL depth
    };

    // Message thread. Oldest first, returned by copy.
    [[nodiscard]] std::vector<TakeRecord> getTakeHistory() const { return takeHistory; }

    // Message thread. Invalid File if out of range.
    [[nodiscard]] juce::File getTakeFile (int takeIndex) const;

    const juce::String getName() const override { return "Recorder"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    // No editor, programs or state.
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
    // Message thread. Closes, deleting empty takes.
    void disposeCurrentWriter();

    // Declared before preparedWriter, to outlive it.
    juce::TimeSliceThread backgroundThread { "Recorder" };

    // Message-thread owned. Only .get() crosses threads.
    std::unique_ptr<RtTakeWriter> preparedWriter;
    juce::File currentTakeFile;     // message-thread only
    bool takeInFlight = false;      // message-thread only

    // Message to audio, one-shot.
    std::atomic<RtTakeWriter*> readyWriter { nullptr };

    // Audio to message, for finalizing.
    std::atomic<RtTakeWriter*> retiredWriter { nullptr };

    // Audio-thread exclusive once picked up.
    RtTakeWriter* activeWriter = nullptr;
    BarQuantizedStart barStart;

    std::atomic<bool> armed { false };
    std::atomic<bool> recording { false };   // true only while activeWriter is actually being fed
    std::atomic<bool> monitorEnabled { true };
    std::atomic<int> bitDepthChoice { 0 };   // 0=16, 1=24, 2=32-float
    ModulatableParam inputGain { 1.0f };

    std::atomic<int64_t> recordedSamples { 0 };   // audio-thread-written, for getElapsedRecordSeconds()
    std::atomic<bool> everWroteSamples { false };  // audio-thread-written, for the empty-take cleanup above
    double currentSampleRate = 44100.0;

    // LevelTapProcessor ballistics, measured post-gain.
    std::atomic<float> peakLevel { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };
    float peakDecayCoeff = 0.0f;
    float rmsSmoothingCoeff = 0.0f;

    // Gained stereo copy, sized once in prepareToPlay.
    juce::AudioBuffer<float> captureScratch;

    // Audio-only writes. See the live waveform DESIGN NOTE.
    std::array<WaveformBucket, maxWaveformBuckets> waveformBuckets {};
    std::atomic<int> waveformBucketCount { 0 };
    std::atomic<int> waveformGeneration { 0 };
    int waveformSamplesPerBucket = 1;   // recomputed in prepareToPlay()
    float waveformAccumMin = 0.0f;
    float waveformAccumMax = 0.0f;
    int waveformAccumSamples = 0;

    // Message thread only.
    std::vector<TakeRecord> takeHistory;
    int currentTakeBits = 16;   // latched: the param may change.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RecorderProcessor)
};

} // namespace loom
