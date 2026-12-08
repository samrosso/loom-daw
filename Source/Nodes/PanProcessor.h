#pragma once

#include "ModulatableParam.h"
#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo pan, matching buildDescriptor's Pan case.

    DESIGN NOTE: linear balance, not equal power.
*/
class PanProcessor final : public NodeProcessorBase, public ParameterizedNode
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
private:
    static constexpr uint32_t panParamId = 1;

    ModulatableParam pan { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PanProcessor)
};

} // namespace loom
