#pragma once

#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Two mono ins to stereo, NodeKind::StereoMerger. */
class StereoMergerProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    StereoMergerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override { juce::ignoreUnused (paramId, value); }

    const juce::String getName() const override { return "Stereo Merger"; }
private:
    // Sized once in prepareToPlay.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoMergerProcessor)
};

} // namespace loom
