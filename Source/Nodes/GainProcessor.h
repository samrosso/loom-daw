#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Stereo in -> stereo out, one smoothed gain parameter. Port/param ids match
    ProjectController::buildDescriptor's NodeKind::Gain case exactly. */
class GainProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    GainProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // The "Gain" param is dB (ProjectController::buildDescriptor reads this
    // range); -60 dB is silence. See DecibelRange.
    static constexpr DecibelRange gainRange { -60.0f, 12.0f, true };

    const juce::String getName() const override { return "Gain"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    // AudioProcessor's remaining pure virtuals — Loom's native nodes have no
    // plugin-style editor/program/state surface, so these are all no-ops.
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
    // Matches the "Gain" ParamDescriptor.id in ProjectController::buildDescriptor.
    static constexpr uint32_t gainParamId = 1;

    // §2.3: parameter changes from the message thread go through "the normal
    // JUCE-safe paths" — juce::SmoothedValue::setTargetValue (writer) /
    // getNextValue (reader) is that path, used exactly as JUCE's own plugin
    // examples do. It also directly prevents zipper noise on a knob move,
    // which is part of what M3's "no dropout" acceptance criterion is
    // actually asking for. ModulatableParam is that SmoothedValue plus the
    // router's per-sample / de-smooth hooks — see its own header.
    ModulatableParam gain { 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GainProcessor)
};

} // namespace loom
