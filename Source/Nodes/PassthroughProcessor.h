#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Identity pass-through for GroupInput, GroupOutput and Meter.
    Groups need a real graph node to redirect onto.
    Wide bus like Mixer; processBlock() is empty.
    MIDI passes through for free.
*/
class PassthroughProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int maxChannels = 32;   // matches MixerProcessor::maxInputs

    PassthroughProcessor();

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }

    const juce::String getName() const override { return "Passthrough"; }
    double getTailLengthSeconds() const override { return 0.0; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PassthroughProcessor)
};

// One Group I/O MIDI port. No audio buses.
class MidiPassthroughProcessor final : public juce::AudioProcessor
{
public:
    MidiPassthroughProcessor() : juce::AudioProcessor (BusesProperties()) {}

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

    const juce::String getName() const override { return "MIDI Passthrough"; }
    double getTailLengthSeconds() const override { return 0.0; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiPassthroughProcessor)
};

} // namespace loom
