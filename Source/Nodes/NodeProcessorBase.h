#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Built-in node processor: no editor, programs or plugin state.
    No MIDI and no tail unless a subclass overrides. */
class NodeProcessorBase : public juce::AudioProcessor
{
public:
    using juce::AudioProcessor::AudioProcessor;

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
};

} // namespace loom
