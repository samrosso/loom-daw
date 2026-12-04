#include "StereoMergerProcessor.h"

namespace loom
{

StereoMergerProcessor::StereoMergerProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("Left In", juce::AudioChannelSet::mono())
                           .withInput ("Right In", juce::AudioChannelSet::mono())
                           .withOutput ("Audio Out", juce::AudioChannelSet::stereo()))
{
}

void StereoMergerProcessor::prepareToPlay (double, int samplesPerBlock)
{
    inputScratch.setSize (2, samplesPerBlock);
}

void StereoMergerProcessor::releaseResources() {}

void StereoMergerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto leftIn = getBusBuffer (buffer, true, 0);
    auto rightIn = getBusBuffer (buffer, true, 1);
    const int numSamples = leftIn.getNumSamples();

    // Read both inputs into an independent scratch copy BEFORE writing Audio
    // Out below - Audio Out aliases these same buffer channels, same
    // aliasing hazard BandSplitterProcessor's own DESIGN NOTE documents.
    if (leftIn.getNumChannels() > 0)
        inputScratch.copyFrom (0, 0, leftIn, 0, 0, numSamples);
    else
        inputScratch.clear (0, 0, numSamples);

    if (rightIn.getNumChannels() > 0)
        inputScratch.copyFrom (1, 0, rightIn, 0, 0, numSamples);
    else
        inputScratch.clear (1, 0, numSamples);

    auto out = getBusBuffer (buffer, false, 0);
    out.copyFrom (0, 0, inputScratch, 0, 0, numSamples);
    out.copyFrom (1, 0, inputScratch, 1, 0, numSamples);
}

} // namespace loom
