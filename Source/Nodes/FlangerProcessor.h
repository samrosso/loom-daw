#pragma once

#include "ModFxDelayLine.h"
#include "ModFxLfo.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/** Stereo flanger, NodeKind::Flanger.

    DESIGN NOTE: custom, juce::dsp::Chorus can't reach flanger delays.
    DESIGN NOTE: Delay is the sweep's shortest point.
    Depth adds up to 5 ms. Stereo offsets the right LFO.
    DESIGN NOTE: read precedes write, stable under |Feedback| < 1.

    Rate is an atomic; others are ModulatableParams. */
class FlangerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t syncParamId = 1;
    static constexpr uint32_t rateHzParamId = 2;
    static constexpr uint32_t rateBeatsParamId = 3;
    static constexpr uint32_t depthParamId = 4;
    static constexpr uint32_t delayParamId = 5;
    static constexpr uint32_t feedbackParamId = 6;
    static constexpr uint32_t stereoParamId = 7;
    static constexpr uint32_t mixParamId = 8;

    static constexpr float minDelayMs = 0.1f;
    static constexpr float maxDelayMs = 10.0f;
    static constexpr float sweepMs = 5.0f;
    static constexpr float maxFeedback = 0.9f;
    static constexpr float minDelaySamples = ModFxDelayLine::minDelaySamples;

    FlangerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return const_cast<FlangerProcessor*> (this)->findSmoothed (paramId) != nullptr;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Flanger"; }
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

    std::atomic<int> syncEnabled { 0 };
    std::atomic<float> rateHz { 0.2f };
    std::atomic<float> rateBeats { 8.0f };

    ModulatableParam depth { 0.6f };
    ModulatableParam delayMs { 1.0f };
    ModulatableParam feedback { 0.5f };
    ModulatableParam stereo { 0.25f };
    ModulatableParam mix { 0.5f };

    // Audio thread only after prepareToPlay.
    ModFxLfo lfo;
    double currentSampleRate = 44100.0;
    ModFxDelayLine line;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlangerProcessor)
};

} // namespace loom
