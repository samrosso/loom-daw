#include "FeedbackDelayProcessor.h"

namespace loom
{

FeedbackDelayTapProcessor::FeedbackDelayTapProcessor (std::shared_ptr<FeedbackDelayState> sharedState)
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
      state (std::move (sharedState))
{
}

void FeedbackDelayTapProcessor::prepareToPlay (double, int samplesPerBlock)
{
    state->prepare (getTotalNumOutputChannels(), samplesPerBlock);
}

void FeedbackDelayTapProcessor::releaseResources() {}

void FeedbackDelayTapProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto& ring = state->storedBlock;
    const int ringLength = ring.getNumSamples();
    const int numChannels = juce::jmin (buffer.getNumChannels(), ring.getNumChannels());
    const int numSamples = buffer.getNumSamples();

    // Past one ring length there is nothing captured yet to replay: the
    // rest of an over-long block is silence. Also covers channels the ring
    // does not have.
    buffer.clear();

    if (ringLength <= 0)
        return;

    const int count = juce::jmin (numSamples, ringLength);
    const int start = state->writePos;
    const int firstRun = juce::jmin (count, ringLength - start);

    for (int ch = 0; ch < numChannels; ++ch)
    {
        buffer.copyFrom (ch, 0, ring, ch, start, firstRun);
        if (count > firstRun)
            buffer.copyFrom (ch, firstRun, ring, ch, 0, count - firstRun);
    }
}

FeedbackDelayCaptureProcessor::FeedbackDelayCaptureProcessor (std::shared_ptr<FeedbackDelayState> sharedState)
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())),
      state (std::move (sharedState))
{
}

void FeedbackDelayCaptureProcessor::prepareToPlay (double, int samplesPerBlock)
{
    state->prepare (getTotalNumInputChannels(), samplesPerBlock);
}

void FeedbackDelayCaptureProcessor::releaseResources() {}

void FeedbackDelayCaptureProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto& ring = state->storedBlock;
    const int ringLength = ring.getNumSamples();
    const int numChannels = juce::jmin (buffer.getNumChannels(), ring.getNumChannels());
    const int numSamples = buffer.getNumSamples();

    if (ringLength <= 0 || numSamples <= 0)
        return;

    // An over-long block keeps only its last ring length of samples, laid
    // down where a sample-by-sample write would have left them.
    const int count = juce::jmin (numSamples, ringLength);
    const int sourceStart = numSamples - count;
    const int start = (state->writePos + sourceStart) % ringLength;
    const int firstRun = juce::jmin (count, ringLength - start);

    for (int ch = 0; ch < numChannels; ++ch)
    {
        ring.copyFrom (ch, start, buffer, ch, sourceStart, firstRun);
        if (count > firstRun)
            ring.copyFrom (ch, 0, buffer, ch, sourceStart + firstRun, count - firstRun);
    }

    state->writePos = (state->writePos + numSamples) % ringLength;
}

} // namespace loom
