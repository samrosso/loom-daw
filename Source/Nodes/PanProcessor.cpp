#include "PanProcessor.h"

namespace loom
{

PanProcessor::PanProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void PanProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    pan.prepare (sampleRate, samplesPerBlock);
}

void PanProcessor::releaseResources() {}

void PanProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    auto* left = numChannels > 0 ? buffer.getWritePointer (0) : nullptr;
    auto* right = numChannels > 1 ? buffer.getWritePointer (1) : nullptr;

    pan.beginBlock();

    if (pan.isSettled())
    {
        const auto p = pan.getTargetValue();
        const auto leftGain = 1.0f - juce::jmax (0.0f, p);
        const auto rightGain = 1.0f + juce::jmin (0.0f, p);

        if (left != nullptr && leftGain != 1.0f)
            juce::FloatVectorOperations::multiply (left, leftGain, numSamples);
        if (right != nullptr && rightGain != 1.0f)
            juce::FloatVectorOperations::multiply (right, rightGain, numSamples);
        return;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        const auto p = pan.getNextValue();
        const auto leftGain = 1.0f - juce::jmax (0.0f, p);
        const auto rightGain = 1.0f + juce::jmin (0.0f, p);

        if (left != nullptr) left[i] *= leftGain;
        if (right != nullptr) right[i] *= rightGain;
    }
}

void PanProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == panParamId)
        pan.setTargetValue (juce::jlimit (-1.0f, 1.0f, value));
}

void PanProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == panParamId)
        pan.pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void PanProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == panParamId)
        pan.setModulationMode (mode);
}

} // namespace loom
