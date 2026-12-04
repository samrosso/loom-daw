#include "StereoUtilityProcessor.h"

namespace loom
{

StereoUtilityProcessor::StereoUtilityProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void StereoUtilityProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    width.prepare (sampleRate, samplesPerBlock);
    trimGain.prepare (sampleRate, samplesPerBlock);
    analyzer.prepare (sampleRate);
}

void StereoUtilityProcessor::releaseResources() {}

void StereoUtilityProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    if (buffer.getNumChannels() < 2)
        return;

    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);
    const auto numSamples = buffer.getNumSamples();

    const auto invL = invertL.load (std::memory_order_relaxed);
    const auto invR = invertR.load (std::memory_order_relaxed);

    width.beginBlock();
    trimGain.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        const auto w = width.getNextValue();
        const auto g = trimGain.getNextValue();

        const auto mid = (left[i] + right[i]) * 0.5f;
        const auto side = (left[i] - right[i]) * 0.5f * w;

        auto outL = mid + side;
        auto outR = mid - side;

        if (invL) outL = -outL;
        if (invR) outR = -outR;

        left[i] = outL * g;
        right[i] = outR * g;
    }

    // DESIGN NOTE: the goniometer points are captured every block, not
    // gated on the node being on screen the way MeterProcessor gates them
    // on its Gonio view. 384 relaxed atomic stores a block are cheap, and
    // gating would need a visibility hand-off from the bridge to the audio
    // thread that nothing else here needs. The bridge filters what is sent.
    analyzer.process (buffer, true);
}

void StereoUtilityProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case widthParamId:    width.setTargetValue (juce::jlimit (0.0f, 2.0f, value)); break;
        case invertLParamId:  invertL.store (value >= 0.5f); break;
        case invertRParamId:  invertR.store (value >= 0.5f); break;
        case trimGainParamId: trimGain.setTargetDecibels (value, trimGainRange); break;
        default: break;
    }
}

void StereoUtilityProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    switch (paramId)
    {
        case widthParamId:    width.pushRamp (values, numSamples); break;
        case trimGainParamId: trimGain.pushRampDecibels (values, numSamples, trimGainRange); break;
        default:              ParameterizedNode::setParamValueRamp (paramId, values, numSamples); break;
    }
}

void StereoUtilityProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case widthParamId:    width.setModulationMode (mode); break;
        case trimGainParamId: trimGain.setModulationMode (mode); break;
        default: break;
    }
}

} // namespace loom
