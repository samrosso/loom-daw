#pragma once

#include "ModulatableParam.h"
#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo gain. Ids match buildDescriptor's Gain case. */
class GainProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    GainProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == gainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // dB; -60 is silence.
    static constexpr DecibelRange gainRange { -60.0f, 12.0f, true };

    const juce::String getName() const override { return "Gain"; }
private:
    // Matches the "Gain" ParamDescriptor.id in ProjectController::buildDescriptor.
    static constexpr uint32_t gainParamId = 1;

    // Smoothed: no zipper, thread safe.
    ModulatableParam gain { 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GainProcessor)
};

} // namespace loom
