#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Independent Left/Right mono ins -> one stereo out, backing
    NodeKind::StereoMerger. No params, no DSP — pure channel routing, the
    mirror image of StereoSplitterProcessor.

    DESIGN NOTE, mono input buses: same "declaration order decides the live
    channel range, GraphModel needs no changes" precedent as Compressor's
    Sidechain bus (CompressorProcessor.h) and Oscillator's mono "FM In"
    (OscillatorProcessor.h), just two mono buses instead of one mono + one
    stereo. */
class StereoMergerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    StereoMergerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override { juce::ignoreUnused (paramId, value); }

    const juce::String getName() const override { return "Stereo Merger"; }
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
    // Scratch copy of both inputs, sized once in prepareToPlay, never
    // reallocated on the audio thread — same precedent StereoSplitterProcessor
    // and BandSplitterProcessor's own scratch buffers establish. Read
    // defensively before writing Audio Out rather than relying on Audio Out
    // happening to alias the same buffer channels as the two input buses.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoMergerProcessor)
};

} // namespace loom
