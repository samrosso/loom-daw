#include "GainProcessor.h"

namespace loom
{

GainProcessor::GainProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void GainProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // 20ms: no zipper, still immediate.
    gain.prepare (sampleRate, samplesPerBlock);
}

void GainProcessor::releaseResources() {}

void GainProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    auto* const* channelData = buffer.getArrayOfWritePointers();

    gain.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        const auto g = gain.getNextValue();

        for (int ch = 0; ch < numChannels; ++ch)
            channelData[ch][i] *= g;
    }
}

void GainProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == gainParamId)
        gain.setTargetDecibels (value, gainRange);
}

void GainProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == gainParamId)
        gain.pushRampDecibels (values, numSamples, gainRange);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void GainProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == gainParamId)
        gain.setModulationMode (mode);
}

} // namespace loom
