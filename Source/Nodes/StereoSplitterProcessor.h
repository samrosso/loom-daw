#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo in -> independent Left/Right mono outs, backing
    NodeKind::StereoSplitter. No params, no DSP — pure channel routing,
    letting the two channels feed separate downstream chains.

    DESIGN NOTE, mono output buses: the first node with more than one audio
    OUTPUT bus where the buses are mono rather than stereo (BandSplitter's
    three OUTPUT buses are each stereo; Oscillator's mono "FM In" is an
    INPUT). GraphModel::audioChannelRangeForPort's declaration-order
    cumulative sum handles this the same way regardless of bus width, so no
    GraphModel changes were needed — same precedent BandSplitterProcessor.h's
    own "multi-output buses" DESIGN NOTE documents. Output bus 0 (Left)
    aliases the same process-block buffer channel as the main input bus's
    channel 0, same as any ordinary in-place effect. */
class StereoSplitterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    StereoSplitterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override { juce::ignoreUnused (paramId, value); }

    const juce::String getName() const override { return "Stereo Splitter"; }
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
    // Scratch copy of the input, sized once in prepareToPlay, never
    // reallocated on the audio thread — same precedent BandSplitterProcessor's
    // scratch buffers and SaturationProcessor::dryBuffer already establish. Needed
    // because output bus 0 (Left) aliases the input's own channel 0, so the
    // Right output must be read from a copy taken before that alias is
    // overwritten.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoSplitterProcessor)
};

} // namespace loom
