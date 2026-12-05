#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/**
    Minimal real VST3 for hosting tests.
    DESIGN NOTE: built here, since committing plugins is forbidden.

    One `level` gain parameter and a real editor.
    Plus a disabled-by-default "Sidechain" input bus.
*/
class LoomTestPluginProcessor final : public juce::AudioProcessor
{
public:
    LoomTestPluginProcessor();
    ~LoomTestPluginProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Loom Test Plugin"; }
    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // Real state, so persistence tests aren't no-ops.
    // `level` is 0..1, so plain equals normalised.
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioParameterFloat& getLevelParameter() noexcept { return *level; }

private:
    juce::AudioParameterFloat* level = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomTestPluginProcessor)
};
