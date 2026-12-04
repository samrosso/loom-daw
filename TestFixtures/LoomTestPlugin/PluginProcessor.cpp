#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <cstring>

LoomTestPluginProcessor::LoomTestPluginProcessor()
    // M11: a second input bus, disabled by default (the `false`, matching
    // how a real sidechain-capable plugin typically ships). Exercises
    // ProjectController::buildPluginAudioPorts/setPluginBusEnabled against
    // an actual multi-bus plugin instance rather than only against
    // LoomTestPlugin's usual single-bus stereo shape.
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                       .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)
                                       .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    addParameter (level = new juce::AudioParameterFloat (
        juce::ParameterID { "level", 1 }, "Level", juce::NormalisableRange<float> (0.0f, 1.0f), 0.5f));
}

void LoomTestPluginProcessor::prepareToPlay (double, int)
{
    // latency-compensation pass: a fixed, nonzero value so
    // PluginHostingTests.cpp can prove JUCE's own VST3 host-side relay
    // (VST3PluginInstance::prepareToPlay reading processor->getLatencySamples()
    // back through the IAudioProcessor interface, confirmed by reading
    // juce_VST3PluginFormatImpl.h) actually reaches Loom's plugin-loading
    // pipeline for a real fixture, the same proof LoomClapTestPlugin's
    // clap.latency extension gives the CLAP path.
    setLatencySamples (128);
}
void LoomTestPluginProcessor::releaseResources() {}

bool LoomTestPluginProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // M11: the sidechain bus (index 1) may be stereo (enabled) or disabled.
    // Anything else, or a non-stereo main bus, is rejected.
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

// Required, standard JUCE plugin-client boilerplate: juce_audio_plugin_client
// looks up this exact symbol by name.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LoomTestPluginProcessor();
}
