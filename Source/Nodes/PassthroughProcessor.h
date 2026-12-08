#pragma once

#include "NodeProcessorBase.h"

namespace loom
{

/**
    Identity pass-through for GroupInput, GroupOutput and Meter.
    Groups need a real graph node to redirect onto.
    Wide bus like Mixer; processBlock() is empty.
    MIDI passes through for free.
*/
class PassthroughProcessor final : public NodeProcessorBase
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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PassthroughProcessor)
};

// One Group I/O MIDI port. No audio buses.
class MidiPassthroughProcessor final : public NodeProcessorBase
{
public:
    MidiPassthroughProcessor() : NodeProcessorBase (BusesProperties()) {}

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

    const juce::String getName() const override { return "MIDI Passthrough"; }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiPassthroughProcessor)
};

} // namespace loom
