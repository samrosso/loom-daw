#include "StereoSplitterProcessor.h"

namespace loom
{

StereoSplitterProcessor::StereoSplitterProcessor()
    : AudioProcessor (BusesProperties()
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

    // Read the input into an independent scratch copy BEFORE writing any
    // output below - output bus 0 (Left) aliases these same buffer channels,
    // same aliasing hazard BandSplitterProcessor's own DESIGN NOTE documents.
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
