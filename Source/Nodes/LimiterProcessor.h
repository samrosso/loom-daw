#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <vector>

namespace loom
{

/** Lookahead brickwall limiter, NodeKind::Limiter.

    DESIGN NOTE: averaged window minima never overshoot.
    A final clamp catches float drift.
    DESIGN NOTE: Lookahead is stepped, never modulated.
    Changes rebuild the graph and may glitch. */
class LimiterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t inputGainParamId = 1;
    static constexpr uint32_t ceilingParamId = 2;
    static constexpr uint32_t releaseParamId = 3;
    static constexpr uint32_t lookaheadParamId = 4;

    // Input Gain is dB, see DecibelRange.
    static constexpr DecibelRange inputGainRange { 0.0f, 24.0f, false };
    static constexpr float maxLookaheadMs = 10.0f;

    LimiterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == inputGainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. True if latency changed: rebuild.
    bool syncLatencyToLookahead();

    // Public so tests and GraphModel agree.
    static int lookaheadSamplesFor (float lookaheadMs, double sampleRate) noexcept;

    // Block peak gain reduction, dB, >= 0.
    float getCurrentGainReductionDb() const noexcept { return currentGainReductionDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Limiter"; }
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
    void resetPipeline (float startGain) noexcept;

    ModulatableParam inputGain { 1.0f };

    std::atomic<float> ceilingDb { -0.3f };
    std::atomic<float> releaseMs { 100.0f };
    std::atomic<float> lookaheadMs { 2.0f };

    std::atomic<float> currentGainReductionDb { 0.0f };

    double currentSampleRate = 44100.0;

    // Audio state, sized for maximum lookahead.
    int capacity = 0;              // lookahead + 1, at max.
    int activeLookahead = -1;      // -1 forces reset.
    std::vector<float> delayLine[2];
    int delayWritePos = 0;

    // Sliding window minimum: a monotonic queue in a ring.
    std::vector<float> queueValue;
    std::vector<int64_t> queueTime;
    int queueCapacity = 0;
    int queueHead = 0;
    int queueSize = 0;
    int64_t sampleCounter = 0;

    float releaseEnvelope = 1.0f;

    // Moving average over the window.
    std::vector<float> boxRing;
    int boxPos = 0;
    double boxSum = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LimiterProcessor)
};

} // namespace loom
