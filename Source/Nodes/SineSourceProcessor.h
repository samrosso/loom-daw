#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Sine test fixture, not a NodeKind.
    Used by render tests and --audio-selftest.
*/
class SineSourceProcessor final : public juce::AudioProcessor
{
public:
    explicit SineSourceProcessor (float frequencyHz = 440.0f, float amplitude = 0.5f);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "SineSource (test fixture)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    const float frequency;
    const float amplitude;
    double phase = 0.0;
    double phaseIncrement = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SineSourceProcessor)
};

} // namespace loom
