#pragma once

#include "ModFxLfo.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>

namespace loom
{

/** Stereo in -> stereo out phaser backing NodeKind::Phaser.

    A chain of first-order allpass stages per channel, each with the same
    swept break frequency, mixed back with the dry signal: every pair of
    stages makes one notch. Feedback takes the chain's previous output
    sample back into its input, which sharpens the notches into peaks.

    DESIGN NOTE, custom instead of juce::dsp::Phaser: the JUCE class has a
    fixed 6 stages and one LFO for both channels. Stages here are
    selectable (2 to 12, even only, so every stage pair is a full notch)
    and the right channel's LFO runs Stereo turns ahead of the left's.
    User choice over wrapping JUCE.

    DESIGN NOTE, sweep: the break frequency is Freq * 2^(Depth * 2 * lfo)
    with a sine lfo in [-1, 1], so Depth 1 sweeps two octaves either side
    of Freq, log-spaced like the ear hears it. Clamped to [20 Hz, 0.45 fs].
    The allpass coefficient is recomputed every sample (one tan per stage
    set, not per stage): cheap, and exact at any sweep speed.

    DESIGN NOTE, feedback: the loop is the allpass chain plus one sample of
    delay, so its gain magnitude is |Feedback| at every frequency and the
    loop is stable for any |Feedback| < 1. Capped at +-0.9 like Chorus, so
    resonant peaks stay under +20 dB.

    Depth, Freq, Feedback, Stereo and Mix are ModulatableParams (smoothed,
    per-sample under High-quality modulation). Rate only sets the phase
    increment, so a plain atomic cannot click. Sync and the synced Rate are
    handled by ModFxLfo. */
class PhaserProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t syncParamId = 1;
    static constexpr uint32_t rateHzParamId = 2;
    static constexpr uint32_t rateBeatsParamId = 3;
    static constexpr uint32_t depthParamId = 4;
    static constexpr uint32_t freqParamId = 5;
    static constexpr uint32_t feedbackParamId = 6;
    static constexpr uint32_t stagesParamId = 7;
    static constexpr uint32_t stereoParamId = 8;
    static constexpr uint32_t mixParamId = 9;

    static constexpr int maxStages = 12;
    // Stages is a stepped index: index i runs 2 * (i + 1) stages.
    static constexpr int maxStagesIndex = maxStages / 2 - 1;
    static constexpr int stagesForIndex (int index) noexcept { return 2 * (index + 1); }

    static constexpr float maxFeedback = 0.9f;
    static constexpr float sweepOctaves = 2.0f;
    static constexpr float minFreqHz = 50.0f;
    static constexpr float maxFreqHz = 5000.0f;

    PhaserProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Phaser"; }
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

    // Allpass coefficient for a break frequency, public for tests.
    static float allpassCoefficient (float hz, double sampleRate) noexcept;

private:
    ModulatableParam* findSmoothed (uint32_t paramId) noexcept;

    std::atomic<int> syncEnabled { 0 };
    std::atomic<float> rateHz { 0.5f };
    std::atomic<float> rateBeats { 4.0f };
    std::atomic<int> stagesIndex { 1 };

    ModulatableParam depth { 0.6f };
    ModulatableParam freqHz { 800.0f };
    ModulatableParam feedback { 0.4f };
    ModulatableParam stereo { 0.25f };
    ModulatableParam mix { 0.5f };

    // Audio thread only.
    ModFxLfo lfo;
    double currentSampleRate = 44100.0;
    std::array<std::array<float, maxStages>, 2> allpassState {};
    std::array<float, 2> feedbackState {};
    // The stage count the last block ran with; -1 right after prepare.
    int activeStages = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PhaserProcessor)
};

} // namespace loom
