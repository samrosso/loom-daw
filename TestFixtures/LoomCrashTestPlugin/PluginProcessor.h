#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/**
    Deliberately crashes on construction: a test double for §8 M6's
    acceptance criterion ("scanning a deliberately crash-inducing test
    plugin... kills only the scanner process; the main app stays up"), not a
    real third-party plugin (§2.3 forbids committing one either way).

    Crashing in the constructor means it's caught regardless of whether the
    caller only scans (VST3PluginFormat::findAllTypesForFile(), which loads
    the module and queries its factory without necessarily instantiating) or
    goes on to instantiate (AudioPluginFormatManager::createPluginInstance()).
    PluginHost::loadVst3() always does both, so this crashes exactly where a
    real badly-behaved plugin would: inside the host's own scan/load call.
*/
class LoomCrashTestPluginProcessor final : public juce::AudioProcessor
{
public:
    LoomCrashTestPluginProcessor();

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override { return true; }
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }

    const juce::String getName() const override { return "Loom Crash Test Plugin"; }
    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomCrashTestPluginProcessor)
};
