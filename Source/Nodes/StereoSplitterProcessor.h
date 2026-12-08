#pragma once

#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo to two mono outs, NodeKind::StereoSplitter.

    DESIGN NOTE, mono output buses: Left aliases input channel 0.
*/
class StereoSplitterProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    StereoSplitterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override { juce::ignoreUnused (paramId, value); }

    const juce::String getName() const override { return "Stereo Splitter"; }
private:
    // Sized once. Right reads before Left overwrites.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoSplitterProcessor)
};

} // namespace loom
