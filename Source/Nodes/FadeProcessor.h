#pragma once

#include "ModulatableParam.h"
#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Equal-power crossfader.
    Balance -1 is In 1, +1 is In 2.

    DESIGN NOTE: the user chose equal power over linear.
    DESIGN NOTE: per-sample trig is accepted. */
class FadeProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    FadeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == balanceParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Fade"; }
private:
    static constexpr uint32_t balanceParamId = 1;

    ModulatableParam balance { 0.0f };

    // Input copy: Audio Out aliases In 1.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FadeProcessor)
};

} // namespace loom
