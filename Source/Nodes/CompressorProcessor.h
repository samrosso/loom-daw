#pragma once

#include "KeyInputNode.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>

namespace loom
{

/** Stereo compressor, NodeKind::Compressor.

    DESIGN NOTE: hand-rolled for RMS, GR and sidechain.
    DESIGN NOTE: Sidechain is a second bus,
    declared after "Audio In". Detects only while wired.
    DESIGN NOTE: RMS integrates about 300ms. */
class CompressorProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // CompressorTraits' Sidechain port.
    static constexpr PortId sidechainPortId = 2;
    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    static constexpr uint32_t thresholdParamId = 1;
    static constexpr uint32_t ratioParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t makeupGainParamId = 5;
    // Makeup Gain is dB, see DecibelRange.
    static constexpr DecibelRange makeupGainRange { 0.0f, 24.0f, false };
    static constexpr uint32_t detectionModeParamId = 6;

    enum class DetectionMode { Peak = 0, Rms = 1 };

    CompressorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == makeupGainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Gain reduction in dB, >= 0. Atomic UI readout.
    float getCurrentGainReductionDb() const noexcept { return currentGainReductionDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Compressor"; }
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
    ModulatableParam makeupGain { 1.0f };
    // Smoothed dB gain: this IS the attack/release.
    float smoothedGainDb = 0.0f;
    // Mean-square, advanced only in Rms mode.
    float rmsEnvelope = 0.0f;

    std::atomic<float> thresholdDb { -18.0f };
    std::atomic<float> ratio { 4.0f };
    std::atomic<float> attackMs { 10.0f };
    std::atomic<float> releaseMs { 100.0f };
    std::atomic<int> detectionMode { 0 };   // DetectionMode

    std::atomic<float> currentGainReductionDb { 0.0f };   // see getCurrentGainReductionDb()

    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompressorProcessor)
};

} // namespace loom
