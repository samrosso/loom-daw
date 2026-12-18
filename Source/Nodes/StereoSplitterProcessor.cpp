#include "StereoSplitterProcessor.h"

namespace loom
{

StereoSplitterProcessor::StereoSplitterProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("Audio In", juce::AudioChannelSet::stereo())
                              .withOutput ("Left Out", juce::AudioChannelSet::mono())
                              .withOutput ("Right Out", juce::AudioChannelSet::mono()))
{
}

void StereoSplitterProcessor::prepareToPlay (double, int samplesPerBlock)
{
    inputScratch.setSize (2, samplesPerBlock);
}

void StereoSplitterProcessor::releaseResources() {}

void StereoSplitterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto inBus = getBusBuffer (buffer, true, 0);
    const int numSamples = inBus.getNumSamples();
    const int channels = juce::jmin (2, inBus.getNumChannels());

    // Copy input first: output bus 0 aliases it.
    for (int ch = 0; ch < channels; ++ch)
        inputScratch.copyFrom (ch, 0, inBus, ch, 0, numSamples);

    auto leftOut = getBusBuffer (buffer, false, 0);
    leftOut.copyFrom (0, 0, inputScratch, 0, 0, numSamples);

    if (channels > 1)
    {
        auto rightOut = getBusBuffer (buffer, false, 1);
        rightOut.copyFrom (0, 0, inputScratch, 1, 0, numSamples);
    }
}

} // namespace loom
