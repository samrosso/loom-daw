#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>

namespace loom
{

/** Stereo delay modeled on Ableton's, NodeKind::Delay.
    Unrelated to FeedbackDelay, which closes graph cycles.

    Two mono DelayLines: setDelay() is shared per instance.
    Time changes ramp, giving a repitch glide.

    DESIGN NOTE: no Modulation section, agreed with user.
    DESIGN NOTE: Ping Pong feeds mono input to Left.
    Freeze overrides it, looping each channel.
    DESIGN NOTE: Division reuses Lfo's table plus Mod.
    Times clamp to [1, maxDelayMs]. */
class DelayProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t syncParamId = 1;
    static constexpr uint32_t linkParamId = 2;
    static constexpr uint32_t leftTimeMsParamId = 3;
    static constexpr uint32_t leftDivisionParamId = 4;
    static constexpr uint32_t leftNoteModParamId = 5;
    static constexpr uint32_t leftOffsetParamId = 6;
    static constexpr uint32_t rightTimeMsParamId = 7;
    static constexpr uint32_t rightDivisionParamId = 8;
    static constexpr uint32_t rightNoteModParamId = 9;
    static constexpr uint32_t rightOffsetParamId = 10;
    static constexpr uint32_t feedbackParamId = 11;
    static constexpr uint32_t pingPongParamId = 12;
    static constexpr uint32_t filterOnParamId = 13;
    static constexpr uint32_t filterFreqParamId = 14;
    static constexpr uint32_t filterWidthParamId = 15;
    static constexpr uint32_t freezeParamId = 16;
    static constexpr uint32_t dryWetParamId = 17;

    // Order matches buildDescriptor and DeviceNode.tsx labels.
    enum class NoteMod { Straight = 0, Dotted = 1, Triplet = 2 };

    static constexpr float maxDelayMs = 5000.0f;

    DelayProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    const juce::String getName() const override { return "Delay"; }
    double getTailLengthSeconds() const override { return maxDelayMs * 0.001; }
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
    // One channel's delay in ms, clamped.
    static float resolveDelayMs (bool synced, float freeMs, int division, int noteMod, float offsetMs, double bpm) noexcept;

    void pushParameters();

    // MSVC rejects a braced array initializer here.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> delayLine[2];
    juce::dsp::IIR::Filter<float> feedbackFilter[2];

    juce::SmoothedValue<float> delayTimeSamples[2];

    std::atomic<int> syncEnabled { 1 };
    std::atomic<int> linkEnabled { 1 };
    std::atomic<float> leftTimeMs { 375.0f };
    std::atomic<int> leftDivision { 3 };
    std::atomic<int> leftNoteMod { 0 };
    std::atomic<float> leftOffsetMs { 0.0f };
    std::atomic<float> rightTimeMs { 375.0f };
    std::atomic<int> rightDivision { 3 };
    std::atomic<int> rightNoteMod { 0 };
    std::atomic<float> rightOffsetMs { 0.0f };
    std::atomic<float> feedback { 30.0f };   // percent, 0..95
    std::atomic<int> pingPongEnabled { 0 };
    std::atomic<int> filterOnEnabled { 0 };
    std::atomic<float> filterFreqHz { 2000.0f };
    std::atomic<float> filterWidth { 1.0f };
    std::atomic<int> freezeEnabled { 0 };
    std::atomic<float> dryWet { 0.35f };

    double currentSampleRate = 44100.0;
    float appliedFilterFreqHz = -1.0f;   // audio thread; -1 forces apply
    float appliedFilterWidth = -1.0f;
    bool filterWasOn = false;            // audio only. Resets on enable.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DelayProcessor)
};

} // namespace loom
