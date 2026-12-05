#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace loom
{

/**
    DESIGN NOTE: a single cyclic node goes silent.
    So Tap and Capture share a buffer.
    An eventless MIDI link orders tap first.

    DESIGN NOTE: ring of exactly loopDelaySamples.
    DESIGN NOTE: 128 samples on any device.
    GraphModel caps passes to match.
*/
struct FeedbackDelayState
{
    static constexpr int loopDelaySamples = 128;

    juce::AudioBuffer<float> storedBlock;   // ring, loopDelaySamples long.
    int writePos = 0;                       // only capture advances it.

    void prepare (int numChannels, int /*samplesPerBlock*/)
    {
        storedBlock.setSize (numChannels, loopDelaySamples);
        storedBlock.clear();
        writePos = 0;
    }
};

class FeedbackDelayTapProcessor final : public juce::AudioProcessor
{
public:
    explicit FeedbackDelayTapProcessor (std::shared_ptr<FeedbackDelayState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    // MIDI out only so connect() can order nodes.
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }

    const juce::String getName() const override { return "FeedbackDelay (tap)"; }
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

private:
    std::shared_ptr<FeedbackDelayState> state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackDelayTapProcessor)
};

class FeedbackDelayCaptureProcessor final : public juce::AudioProcessor
{
public:
    explicit FeedbackDelayCaptureProcessor (std::shared_ptr<FeedbackDelayState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    // MIDI in only for ordering, never read.
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

    const juce::String getName() const override { return "FeedbackDelay (capture)"; }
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

private:
    std::shared_ptr<FeedbackDelayState> state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackDelayCaptureProcessor)
};

} // namespace loom
