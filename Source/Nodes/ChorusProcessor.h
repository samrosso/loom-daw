#pragma once

#include "ModFxDelayLine.h"
#include "ModFxLfo.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <vector>

namespace loom
{

/** Stereo chorus, NodeKind::Chorus.

    DESIGN NOTE: custom, since juce::dsp::Chorus owns its LFO.
    No grid lock, stereo phase or per-sample params.

    DESIGN NOTE: compatible with the juce::dsp::Chorus version.
    Ids 1..4 keep ranges and meaning, with JUCE's mapping.
    Feedback keeps JUCE's sign, unlike Flanger.
    New params default to legacy values. Renders are close.

    Rate is an atomic; others are ModulatableParams. */
class ChorusProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Ids 1..4 are legacy: never renumber.
    static constexpr uint32_t rateParamId = 1;
    static constexpr uint32_t depthParamId = 2;
    static constexpr uint32_t feedbackParamId = 3;
    static constexpr uint32_t mixParamId = 4;
    static constexpr uint32_t syncParamId = 5;
    static constexpr uint32_t rateBeatsParamId = 6;
    static constexpr uint32_t delayParamId = 7;
    static constexpr uint32_t stereoParamId = 8;

    static constexpr float minRateHz = 0.05f;
    static constexpr float maxRateHz = 5.0f;
    static constexpr float maxRateBeats = 64.0f;
    static constexpr float minDelayMs = 1.0f;
    static constexpr float maxDelayMs = 30.0f;
    static constexpr float sweepMs = 10.0f;
    static constexpr float maxFeedback = 0.9f;

    // All params in id order, also for migration.
    static std::vector<ParamDescriptor> makeParams();

    // Value preserving the old sound for pre-existing saves.
    static float legacyParamValue (uint32_t id, float freshDefault) noexcept;

    ChorusProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return const_cast<ChorusProcessor*> (this)->findSmoothed (paramId) != nullptr;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Chorus"; }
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
    ModulatableParam* findSmoothed (uint32_t paramId) noexcept;

    // Values start at legacy values.
    std::atomic<int> syncEnabled { 0 };
    std::atomic<float> rateHz { 1.0f };
    std::atomic<float> rateBeats { 4.0f };

    ModulatableParam depth { 0.25f };
    ModulatableParam delayMs { 7.0f };
    ModulatableParam feedback { 0.0f };
    ModulatableParam stereo { 0.0f };
    ModulatableParam mix { 0.5f };

    // Audio thread only after prepareToPlay.
    ModFxLfo lfo;
    double currentSampleRate = 44100.0;
    ModFxDelayLine line;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChorusProcessor)
};

} // namespace loom
