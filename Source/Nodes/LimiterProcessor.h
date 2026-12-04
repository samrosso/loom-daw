#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <vector>

namespace loom
{

/** Stereo in -> stereo out lookahead brickwall limiter backing
    NodeKind::Limiter.

    Signal path: Input Gain, then a per-sample stereo-linked gain computer.
    The required gain (Ceiling / peak, capped at 1) runs through a sliding
    window minimum, a release one-pole that only ever rises slower than it
    falls, and a moving average over the same window. The audio is delayed
    by the window length minus one, so every output sample is scaled by a
    gain no larger than the one its own peak required: the ceiling holds
    without overshoot, and the attack is a smooth ramp across the
    lookahead instead of a step.

    DESIGN NOTE, why that ordering holds the ceiling: with window W and
    delay W - 1, the gain applied to input sample s is the average of the
    held minima m[s .. s + W - 1]. Each of those windows contains s, so each
    is <= g[s]. The release stage only ever lowers m (it follows m down at
    once and creeps up toward it), so it keeps that bound. The average of
    values <= g[s] is <= g[s]. A final clamp to +-Ceiling catches float drift
    in the running sum and the one block after a Lookahead change resets
    the pipeline.

    DESIGN NOTE, adjustable lookahead: Lookahead is a stepped 0..10 ms select,
    so it can never be a modulation target and cannot be automated (stepped
    multi-choice params have neither path). Every write to it reaches the
    processor on the message thread, through GraphModel::setParam or
    addLiveNode. GraphModel then calls syncLatencyToLookahead() and, when the
    reported latency moved, rebuilds the graph so latency compensation
    follows. prepareToPlay sets the latency too, for a sample-rate change.
    The audio thread reads its own atomic, so a change lands in processing
    one block before or after the new compensation plan: a short glitch on
    a deliberate settings change, never a crash. Buffers are sized for the
    10 ms maximum in prepareToPlay, so a change never allocates. */
class LimiterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t inputGainParamId = 1;
    static constexpr uint32_t ceilingParamId = 2;
    static constexpr uint32_t releaseParamId = 3;
    static constexpr uint32_t lookaheadParamId = 4;

    // Input Gain is dB - see DecibelRange.
    static constexpr DecibelRange inputGainRange { 0.0f, 24.0f, false };
    static constexpr float maxLookaheadMs = 10.0f;

    LimiterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread only. Sets the reported latency to the current
    // Lookahead at the current sample rate. True when it changed, so the
    // caller knows to rebuild the graph's latency compensation.
    bool syncLatencyToLookahead();

    // The lookahead in samples a given Lookahead setting means at a given
    // rate. Public so tests and GraphModel agree with processBlock on it.
    static int lookaheadSamplesFor (float lookaheadMs, double sampleRate) noexcept;

    // Peak gain reduction over the last block, dB, >= 0. Same plain
    // atomic readout as CompressorProcessor::getCurrentGainReductionDb.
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

    // Audio-thread state, sized in prepareToPlay for the maximum lookahead.
    int capacity = 0;              // max window length W (lookahead + 1)
    int activeLookahead = -1;      // lookahead the pipeline is running at; -1 forces a reset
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
