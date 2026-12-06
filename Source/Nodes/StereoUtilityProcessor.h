#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "Analysis/StereoAnalyzer.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/** Width, phase invert and trim, NodeKind::StereoUtility.
    Width 0 is mono, 1 untouched, 2 extra wide. */
class StereoUtilityProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t widthParamId = 1;
    static constexpr uint32_t invertLParamId = 2;
    static constexpr uint32_t invertRParamId = 3;
    static constexpr uint32_t trimGainParamId = 4;
    // Trim Gain is dB, see DecibelRange.
    static constexpr DecibelRange trimGainRange { -24.0f, 12.0f, false };

    StereoUtilityProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == widthParamId || paramId == trimGainParamId;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Stereo Utility"; }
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

    // Message thread: the output's stereo picture, see StereoAnalyzer.
    [[nodiscard]] float getCorrelation() const noexcept { return analyzer.getCorrelation(); }
    [[nodiscard]] float getWidth() const noexcept { return analyzer.getWidth(); }
    void copyGoniometerPoints (float* xDest, float* yDest) const noexcept { analyzer.copyGoniometerPoints (xDest, yDest); }

private:
    ModulatableParam width { 1.0f };
    ModulatableParam trimGain { 1.0f };
    std::atomic<bool> invertL { false };
    std::atomic<bool> invertR { false };

    StereoAnalyzer analyzer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoUtilityProcessor)
};

} // namespace loom
