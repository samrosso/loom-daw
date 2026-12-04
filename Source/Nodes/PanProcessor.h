#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo in -> stereo out, one smoothed pan parameter [-1, 1]. Port/param
    ids match ProjectController::buildDescriptor's NodeKind::Pan case.

    DESIGN NOTE: this is a simple linear balance control (full pan-right
    scales L to 0 and leaves R at 1), not equal-power panning. Equal-power
    would need a per-sample sin/cos (or a lookup table) for a small perceived
    loudness benefit — not needed to prove M3's graph/DSP wiring is correct,
    which is this milestone's actual goal. Worth revisiting once mixing
    quality, not plumbing, is the thing being worked on.
*/
class PanProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    PanProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Pan"; }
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
    static constexpr uint32_t panParamId = 1;

    ModulatableParam pan { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PanProcessor)
};

} // namespace loom
