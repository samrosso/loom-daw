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

/** Algorithmic stereo reverb, NodeKind::Reverb.

    DESIGN NOTE: FdnReverb replaced Freeverb's metallic combs.
    Ids 1..6 keep meaning; Decay is derived for old saves.
    DESIGN NOTE: tank params update per controlChunk.
    Mix is equal power.
    DESIGN NOTE: v2 legacy values render bit-identical.
    Channels 2..3 hold sidechain in, wet out.
    Read the sidechain before writing wet.
    Ducking applies to wet only. */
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

    // Declaration order is bus order.
    static constexpr PortId audioInPortId = 1;
    static constexpr PortId audioOutPortId = 2;
    static constexpr PortId sidechainPortId = 3;
    static constexpr PortId wetOutPortId = 4;

    static constexpr float maxPreDelayMs = 200.0f;
    static constexpr float maxSyncedPreDelayMs = 500.0f;
    static constexpr float maxDuckDb = 24.0f;

    // Interval choice to semitones.
    static constexpr float intervalSemitones[4] = { 12.0f, 7.0f, 19.0f, -12.0f };

    // Full param list in id order.
    static std::vector<ParamDescriptor> makeParams();

    // The value keeping old saves' sound.
    static float legacyParamValue (uint32_t id, float freshDefault) noexcept;

    // Synced Pre-Delay in ms, capped.
    static float resolveSyncedPreDelayMs (int division, int noteMod, double bpm) noexcept;

    // Last block's peak duck dB, for the meter.
    float getCurrentGainReductionDb() const noexcept { return currentDuckDb.load (std::memory_order_relaxed); }

    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    // Freeverb's RT60 for a Room Size.
    static float legacyRoomSizeToDecaySeconds (float roomSize) noexcept;

    ReverbProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        switch (paramId)
        {
            case roomSizeParamId:
            case dampingParamId:
            case mixParamId:
            case widthParamId:
            case preDelayMsParamId:
            case decayParamId:
            case lowCutParamId:
            case highCutParamId:
            case modulationParamId:
            case earlyParamId:
            case bassDecayParamId:
            case crossoverParamId:
            case diffusionParamId:
            case duckParamId:
            case duckReleaseParamId:
            case shimmerParamId: return true;
            default:             return false;
        }
    }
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
    // Samples per tank param read.
    static constexpr int controlChunk = 32;

    FdnReverb tank;
    EarlyReflections early;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> preDelayLine { 1 };
    juce::dsp::StateVariableTPTFilter<float> lowCutFilter;
    juce::dsp::StateVariableTPTFilter<float> highCutFilter;

    // From prepareToPlay: tests never set getSampleRate().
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

    // v2 params start at legacy values.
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

    // Glides like the free Pre-Delay.
    juce::SmoothedValue<float> syncedDelayMs { 0.0f };
    bool wasSynced = false;
    // Gliding back to free after Sync.
    bool leavingSync = false;

    // Ramped per chunk, idle at 0.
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
