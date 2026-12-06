#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo pan, matching buildDescriptor's Pan case.

    DESIGN NOTE: linear balance, not equal power.
*/
class PanProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    PanProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == panParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Pan"; }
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
    static constexpr uint32_t panParamId = 1;

    ModulatableParam pan { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PanProcessor)
};

} // namespace loom
