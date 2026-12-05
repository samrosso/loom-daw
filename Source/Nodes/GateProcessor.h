#pragma once

#include "KeyInputNode.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/** Noise gate and downward expander with Sidechain.
    Gate uses Hysteresis and Hold; Expander uses Ratio.
    Range caps both.

    DESIGN NOTE: detector falls 60 dB in 50 ms.
    Raw peaks would chatter at zero crossings. Closes slower.
    DESIGN NOTE: wired Sidechain detects even when silent. */
class GateProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // GateTraits' Sidechain port.
    static constexpr PortId sidechainPortId = 2;
    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    static constexpr uint32_t thresholdParamId = 1;
    static constexpr uint32_t rangeParamId = 2;
    static constexpr uint32_t ratioParamId = 3;
    static constexpr uint32_t attackParamId = 4;
    static constexpr uint32_t holdParamId = 5;
    static constexpr uint32_t releaseParamId = 6;
    static constexpr uint32_t hysteresisParamId = 7;
    static constexpr uint32_t modeParamId = 8;

    enum class Mode { Gate = 0, Expander = 1 };

    static constexpr float detectorReleaseSeconds = 0.05f;

    GateProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Block peak gain reduction, dB, >= 0.
    float getCurrentGainReductionDb() const noexcept { return currentGainReductionDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Gate"; }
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
    std::atomic<float> thresholdDb { -40.0f };
    std::atomic<float> rangeDb { 80.0f };
    std::atomic<float> ratio { 2.0f };
    std::atomic<float> attackMs { 1.0f };
    std::atomic<float> holdMs { 50.0f };
    std::atomic<float> releaseMs { 200.0f };
    std::atomic<float> hysteresisDb { 3.0f };
    std::atomic<int> mode { 0 };   // Mode, stored as int for atomic<>

    std::atomic<float> currentGainReductionDb { 0.0f };

    double currentSampleRate = 44100.0;

    // Audio-thread state.
    float detectorEnvelope = 0.0f;
    float gain = 1.0f;
    bool open = false;
    int holdRemaining = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GateProcessor)
};

} // namespace loom
