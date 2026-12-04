#pragma once

#include "KeyInputNode.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "Reverb/EarlyReflections.h"
#include "Reverb/FdnReverb.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <vector>

namespace loom
{

/** Stereo in -> stereo out algorithmic reverb backing NodeKind::Reverb.

    Signal path: input -> Pre-Delay -> FdnReverb tank -> Low Cut / High Cut
    -> Width -> equal-power Mix against the untouched, undelayed input.

    DESIGN NOTE: this node used to wrap juce::Reverb (Freeverb). It was
    replaced by FdnReverb (Reverb/FdnReverb.h) because Freeverb's fixed,
    unmodulated combs ring metallically, its "room size" is only a feedback
    amount with no real decay time, and it has no way to shape the tail's
    spectrum. The param ids 1..6 kept their meaning so saved projects, MIDI
    mappings and automation still bind; Room Size is now geometry only and
    the decay moved to its own Decay param (id 7). Old projects get a Decay
    derived from their Room Size, see legacyRoomSizeToDecaySeconds and
    ProjectState::migrateLegacyParams. The tail still sounds different
    from Freeverb's, by design.

    Smoothing: every continuous param is a ModulatableParam. Mix, Width and
    Pre-Delay advance per sample. The tank and filter params are sampled
    once per controlChunk samples, and FdnReverb ramps its own per-line
    state across each chunk, so they glide too. Pre-Delay changes move the
    read point continuously, which gives a short pitch glide instead of a
    click. Mix is an equal-power crossfade: dry and wet are uncorrelated,
    so a linear one dipped by 3 dB in the middle.

    DESIGN NOTE, v2: Mode, Early, Bass Decay, Crossover, Diffusion, a
    tempo-synced Pre-Delay, Ducking, Shimmer, a Sidechain input and a Wet
    Out output. Every new param has a legacy value that turns its stage
    off or makes it an exact identity (legacyParamValue), and the
    processor starts at those values, so a project saved before v2 renders
    bit for bit as it did (ReverbProcessorTests' fingerprint). A fresh node
    gets the descriptor defaults instead, which differ only for Early.

    Buses: In (0) and Sidechain (1) in, Out (0) and Wet (1) out, so the
    buffer has four channels and channels 2..3 carry the sidechain on entry
    and the wet signal on exit. Each chunk reads its sidechain samples for
    ducking before it writes the wet signal over them. A two-channel buffer
    (the unit tests) simply has neither.

    Ducking: a peak follower (5 ms attack, Duck Release) on the Sidechain
    while a cable is plugged in (KeyInputNode), on the dry input otherwise.
    The reduction maps the follower's level linearly in dB from -40 dBFS
    (none) to 0 dBFS (the full Duck amount), evaluated once per chunk and
    ramped across it. It applies to the wet signal only, before Mix and
    Wet Out. */
class ReverbProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    static constexpr uint32_t roomSizeParamId = 1;
    static constexpr uint32_t dampingParamId = 2;
    static constexpr uint32_t mixParamId = 3;
    static constexpr uint32_t widthParamId = 4;
    static constexpr uint32_t preDelayMsParamId = 5;
    static constexpr uint32_t freezeParamId = 6;
    static constexpr uint32_t decayParamId = 7;
    static constexpr uint32_t lowCutParamId = 8;
    static constexpr uint32_t highCutParamId = 9;
    static constexpr uint32_t modulationParamId = 10;
    static constexpr uint32_t modeParamId = 11;
    static constexpr uint32_t earlyParamId = 12;
    static constexpr uint32_t bassDecayParamId = 13;
    static constexpr uint32_t crossoverParamId = 14;
    static constexpr uint32_t diffusionParamId = 15;
    static constexpr uint32_t syncParamId = 16;
    static constexpr uint32_t divisionParamId = 17;
    static constexpr uint32_t noteModParamId = 18;
    static constexpr uint32_t duckParamId = 19;
    static constexpr uint32_t duckReleaseParamId = 20;
    static constexpr uint32_t shimmerParamId = 21;
    static constexpr uint32_t intervalParamId = 22;

    // Ports, in ReverbTraits' declaration order: inputs then outputs each
    // keep bus order, which is how GraphModel assigns channel ranges.
    static constexpr PortId audioInPortId = 1;
    static constexpr PortId audioOutPortId = 2;
    static constexpr PortId sidechainPortId = 3;
    static constexpr PortId wetOutPortId = 4;

    static constexpr float maxPreDelayMs = 200.0f;
    static constexpr float maxSyncedPreDelayMs = 500.0f;
    static constexpr float maxDuckDb = 24.0f;

    // Interval choice index to semitones.
    static constexpr float intervalSemitones[4] = { 12.0f, 7.0f, 19.0f, -12.0f };

    // The node's full param list, in id order. ReverbTraits builds the
    // descriptor from it; the project migration adds whichever ids an
    // older save lacks.
    static std::vector<ParamDescriptor> makeParams();

    // The value a project saved before `id` existed gets: the one that
    // keeps its old sound exactly. Only Early differs from the default.
    static float legacyParamValue (uint32_t id, float freshDefault) noexcept;

    // Pre-Delay in Sync, in ms: division index into the Delay node's
    // 1/32..16/1 table, Straight/Dotted/Triplet, capped at
    // maxSyncedPreDelayMs.
    static float resolveSyncedPreDelayMs (int division, int noteMod, double bpm) noexcept;

    // Peak duck reduction over the last block, in dB, for the live meter.
    float getCurrentGainReductionDb() const noexcept { return currentDuckDb.load (std::memory_order_relaxed); }

    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    // Freeverb's decay for a given Room Size, as an RT60. Its combs average
    // about 31 ms and loop with gain 0.7 + 0.28 * roomSize. Used to give an
    // old project a Decay close to what it used to hear.
    static float legacyRoomSizeToDecaySeconds (float roomSize) noexcept;

    ReverbProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Reverb"; }
    double getTailLengthSeconds() const override;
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
    // Tank and filter params are read once per this many samples.
    static constexpr int controlChunk = 32;

    FdnReverb tank;
    EarlyReflections early;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> preDelayLine { 1 };
    juce::dsp::StateVariableTPTFilter<float> lowCutFilter;
    juce::dsp::StateVariableTPTFilter<float> highCutFilter;

    // Captured directly from prepareToPlay's own parameter rather than read
    // back via AudioProcessor::getSampleRate(): this processor is exercised
    // directly in tests, where a bare prepareToPlay() never sets it.
    double currentSampleRateHz = 44100.0;

    ModulatableParam roomSize { 0.5f };
    ModulatableParam damping { 0.5f };
    ModulatableParam mix { 0.33f };
    ModulatableParam width { 1.0f };
    ModulatableParam preDelayMs { 0.0f };
    ModulatableParam decaySeconds { 2.5f };
    ModulatableParam lowCutHz { 80.0f };
    ModulatableParam highCutHz { 12000.0f };
    ModulatableParam modulation { 0.3f };
    std::atomic<bool> freeze { false };

    // v2 params, starting at their legacy values (see the DESIGN NOTE).
    ModulatableParam earlyLevel { 0.0f };
    ModulatableParam bassDecay { 1.0f };
    ModulatableParam crossoverHz { 250.0f };
    ModulatableParam diffusion { 1.0f };
    ModulatableParam duckDb { 0.0f };
    ModulatableParam duckReleaseMs { 250.0f };
    ModulatableParam shimmer { 0.0f };
    std::atomic<int> mode { (int) FdnReverb::legacyMode };
    std::atomic<bool> syncOn { false };
    std::atomic<int> division { 1 };
    std::atomic<int> noteMod { 0 };
    std::atomic<int> interval { 0 };

    // Synced Pre-Delay glides like the free one; set from the tempo each block.
    juce::SmoothedValue<float> syncedDelayMs { 0.0f };
    bool wasSynced = false;
    // Sync just switched off: syncedDelayMs glides to the free Pre-Delay
    // before the free one takes over, so the read position never jumps.
    bool leavingSync = false;

    // Early reflections level, ramped per chunk; idle while 0.
    float earlyGain = 0.0f;
    bool earlyActive = false;

    // Ducking state.
    float duckEnvelope = 0.0f;
    float duckGain = 1.0f;
    std::atomic<float> currentDuckDb { 0.0f };

    // Message-thread copies for getTailLengthSeconds.
    std::atomic<float> tailDecaySeconds { 2.5f };
    std::atomic<float> tailPreDelayMs { 0.0f };
    std::atomic<float> tailSyncedPreDelayMs { 0.0f };

    // Equal-power gains cached against the last mix value.
    float cachedMix = -1.0f;
    float cachedDryGain = 1.0f;
    float cachedWetGain = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReverbProcessor)
};

} // namespace loom
