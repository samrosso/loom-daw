#include "SineSourceProcessor.h"

namespace loom
{

SineSourceProcessor::SineSourceProcessor (float frequencyHz, float amplitudeIn)
    : NodeProcessorBase (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo()))
    , frequency (frequencyHz)
    , amplitude (amplitudeIn)
{
}

void SineSourceProcessor::prepareToPlay (double sampleRate, int)
{
    phase = 0.0;
    phaseIncrement = juce::MathConstants<double>::twoPi * static_cast<double> (frequency) / sampleRate;
}

void SineSourceProcessor::releaseResources() {}

void SineSourceProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    for (int i = 0; i < numSamples; ++i)
    {
        const auto sample = static_cast<float> (std::sin (phase)) * amplitude;

        for (int ch = 0; ch < numChannels; ++ch)
            buffer.getWritePointer (ch)[i] = sample;

        phase += phaseIncrement;
        if (phase >= juce::MathConstants<double>::twoPi)
            phase -= juce::MathConstants<double>::twoPi;
    }
}

} // namespace loom
