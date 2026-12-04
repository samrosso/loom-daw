#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <cstring>

LoomTestPluginProcessor::LoomTestPluginProcessor()
    // Second input bus, disabled by default like real sidechains.
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                       .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)
                                       .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    addParameter (level = new juce::AudioParameterFloat (
        juce::ParameterID { "level", 1 }, "Level", juce::NormalisableRange<float> (0.0f, 1.0f), 0.5f));
}

void LoomTestPluginProcessor::prepareToPlay (double, int)
{
    // Nonzero, to prove latency reaches Loom.
    setLatencySamples (128);
}
void LoomTestPluginProcessor::releaseResources() {}

bool LoomTestPluginProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Sidechain: stereo or disabled. Main must be stereo.
    const auto sidechain = layouts.getChannelSet (true, 1);
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
        && (sidechain == juce::AudioChannelSet::stereo() || sidechain == juce::AudioChannelSet::disabled());
}

void LoomTestPluginProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    buffer.applyGain (level->get());
}

void LoomTestPluginProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const float value = level->get();
    destData.append (&value, sizeof (value));
}

void LoomTestPluginProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (sizeInBytes < (int) sizeof (float))
        return;

    float value = 0.0f;
    std::memcpy (&value, data, sizeof (value));
    level->setValueNotifyingHost (value);
}

juce::AudioProcessorEditor* LoomTestPluginProcessor::createEditor()
{
    return new LoomTestPluginEditor (*this);
}

// Required: the JUCE plugin client looks up this symbol.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LoomTestPluginProcessor();
}
