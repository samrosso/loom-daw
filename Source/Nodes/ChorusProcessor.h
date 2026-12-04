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

/** Stereo in -> stereo out chorus backing NodeKind::Chorus.

    One modulated delay line per channel around a centre Delay, mixed with
    the dry signal. Same building blocks as FlangerProcessor: ModFxDelayLine
    (Hermite read) and ModFxLfo (free Hz or tempo-synced beat length).

    DESIGN NOTE, custom instead of juce::dsp::Chorus (the M11 version):
    that class owns its LFO, so it can neither lock phase to the bar grid
    for Sync nor run the right channel's LFO ahead of the left's, and it
    only takes its params once per block. Same reasons as the flanger.

    DESIGN NOTE, compatibility with the juce::dsp::Chorus version: Rate,
    Depth, Feedback and Mix keep ids 1..4, their ranges and their meaning.
    delay = max(1 ms, Delay + Depth * sweepMs * lfo) with a sine lfo in
    [-1, 1] and sweepMs 10, which is JUCE's own mapping (20 ms modulation
    times its 0.5 oscillator volume, centre 7 ms, floored at 1 ms). Feedback
    keeps JUCE's sign: the line is written with dry - Feedback * wet, the
    opposite of Flanger's, so an old "Metallic Flange" preset at -0.85
    still rings the same way. The new params (Sync, synced Rate, Delay,
    Stereo) start at legacyParamValue, which reproduces the old node: Delay
    7 ms and Stereo 0, one LFO for both channels like JUCE's.
    ProjectState::migrateLegacyParams appends them at those values to a
    Chorus saved before they existed. Renders are close, not bit-exact:
    Hermite replaces JUCE's linear read, ModulatableParam's 20 ms ramps
    replace JUCE's 50 ms ones, and the feedback loop is one sample shorter.

    Depth, Delay, Feedback, Stereo and Mix are ModulatableParams. Rate is a
    plain atomic (it only sets the phase increment). */
class ChorusProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Ids 1..4 date from the juce::dsp::Chorus version; never renumber.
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

    // The node's full param list, in id order. ChorusTraits builds the
    // descriptor from it; the project migration appends whichever ids an
    // older save lacks.
    static std::vector<ParamDescriptor> makeParams();

    // The value a Chorus saved before `id` existed gets: the one that keeps
    // its old sound. Only Stereo differs from the fresh default.
    static float legacyParamValue (uint32_t id, float freshDefault) noexcept;

    ChorusProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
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

    // Every value starts at its legacy value (see the DESIGN NOTE).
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
