#include "FadeProcessor.h"

#include <cmath>

namespace loom
{

FadeProcessor::FadeProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput  ("Audio In 1", juce::AudioChannelSet::stereo(), true)
                           .withInput  ("Audio In 2", juce::AudioChannelSet::stereo(), true)
                           .withOutput ("Audio Out",  juce::AudioChannelSet::stereo(), true))
{
}

void FadeProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    balance.prepare (sampleRate, samplesPerBlock);
    inputScratch.setSize (4, samplesPerBlock);
}

void FadeProcessor::releaseResources() {}

void FadeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto in1 = getBusBuffer (buffer, true, 0);
    auto in2 = getBusBuffer (buffer, true, 1);
    const int numSamples = buffer.getNumSamples();

    // Read BOTH inputs into an independent scratch copy BEFORE writing Audio
    // Out below — Audio Out aliases Audio In 1's buffer channels, the same
    // aliasing hazard StereoMergerProcessor / AudioSwitchProcessor document.
    // An input bus with fewer than 2 live channels (nothing connected) just
    // contributes silence — no gain compensation.
    for (int ch = 0; ch < 2; ++ch)
    {
        if (in1.getNumChannels() > ch)
            inputScratch.copyFrom (ch, 0, in1, ch, 0, numSamples);
        else
            inputScratch.clear (ch, 0, numSamples);

        if (in2.getNumChannels() > ch)
            inputScratch.copyFrom (ch + 2, 0, in2, ch, 0, numSamples);
        else
            inputScratch.clear (ch + 2, 0, numSamples);
    }

    auto out = getBusBuffer (buffer, false, 0);
    const int numOutChannels = out.getNumChannels();

    const float* in1L = inputScratch.getReadPointer (0);
    const float* in1R = inputScratch.getReadPointer (1);
    const float* in2L = inputScratch.getReadPointer (2);
    const float* in2R = inputScratch.getReadPointer (3);

    float* outL = numOutChannels > 0 ? out.getWritePointer (0) : nullptr;
    float* outR = numOutChannels > 1 ? out.getWritePointer (1) : nullptr;

    balance.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        const float k = balance.getNextValue();

        // Equal-power law — see FadeProcessor.h's DESIGN NOTE. p maps
        // [-1, 1] -> [0, 1]; theta sweeps 0 -> pi/2; g1^2 + g2^2 == 1 for
        // every k, so summed power stays constant across the whole sweep.
        const float p = (k + 1.0f) * 0.5f;
        const float theta = p * juce::MathConstants<float>::halfPi;
        const float g1 = std::cos (theta);
        const float g2 = std::sin (theta);

        if (outL != nullptr) outL[i] = g1 * in1L[i] + g2 * in2L[i];
        if (outR != nullptr) outR[i] = g1 * in1R[i] + g2 * in2R[i];
    }
}

void FadeProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == balanceParamId)
        balance.setTargetValue (juce::jlimit (-1.0f, 1.0f, value));
}

void FadeProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == balanceParamId)
        balance.pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void FadeProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == balanceParamId)
        balance.setModulationMode (mode);
}

} // namespace loom
