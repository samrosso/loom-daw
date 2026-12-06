#pragma once

#include "../Graph/GraphTypes.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "StereoTakeWriter.h"

#include <array>
#include <atomic>
#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

namespace loom
{

/**
    Up to 16 stereo inputs to one output.
    Input ids are dense; removal renumbers later ones.

    DESIGN NOTE: one fixed 32-channel discrete bus.
    Unconnected channels are cleared, so spares cost nothing.
    Adding inputs never renegotiates the layout.
*/
class MixerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int maxInputs = 16;

    // Floor for removeMixerInput: a fresh node's count.
    static constexpr int minInputs = 2;

    // Mute ids pair with Level ids, offset clear.
    static constexpr uint32_t muteParamBase = 100;

    // Same pairing for Rec. setParamValue only flags;
    // ProjectController opens files, so restores never record.
    static constexpr uint32_t recordArmParamBase = 200;

    // Post-mix gain, same dB range as Level.
    static constexpr uint32_t outputLevelParamId = 300;

    // Fixed 24-bit for every channel take.
    static constexpr int recordBitsPerSample = 24;

    // Level params are dB, stored as linear gain.
    // The -60 floor matches the meters. Mute silences.
    static constexpr float minLevelDb = -60.0f;
    static constexpr float maxLevelDb = 3.0f;

    // Shared by buildDescriptor and the old-project migration.
    static ParamDescriptor makeOutputLevelParam();

    MixerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == outputLevelParamId || (paramId >= 1 && paramId <= (uint32_t) maxInputs)
               || (paramId > muteParamBase && paramId <= muteParamBase + (uint32_t) maxInputs);
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread, 0-based pair. Records pre-fader.
    // Prepare opens files early, so takes align.
    bool prepareChannelTake (int pairIndex, const juce::File& file);
    void finalizeChannelTake (int pairIndex);
    void finalizeAllChannelTakes();
    [[nodiscard]] bool hasChannelTakeInFlight (int pairIndex) const noexcept;

    // Next take starts on a bar. Call before arming.
    void requestChannelStartAtNextBar (int pairIndex);

    // Message thread, before the Mute write it affects.
    // Later plain writes cancel it. Immediate while stopped.
    void quantizeNextMute (int pairIndex, bool atNextBar = true);

    // Any thread.
    [[nodiscard]] bool isChannelRecordArmed (int pairIndex) const noexcept;
    [[nodiscard]] bool isChannelRecording (int pairIndex) const noexcept;
    [[nodiscard]] bool isChannelWaitingForBar (int pairIndex) const noexcept;
    // True while the Mute waits for the bar.
    [[nodiscard]] bool isChannelMuteWaitingForBar (int pairIndex) const noexcept;

    const juce::String getName() const override { return "Mixer"; }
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
    // Ids 1..maxInputs, in port order.
    // Effective gains: mute ramps these, not appliedLevel.
    //
    // DESIGN NOTE: only audio writes these targets.
    // Message thread publishes atomics, applied in processBlock.
    std::array<ModulatableParam, maxInputs> levels;

    // Audio only. dB to linear ramp scratch.
    std::vector<float> dbToGainScratch;

    // Audio only, see processBlock's DESIGN NOTE.
    std::vector<float> mixScratchL;
    std::vector<float> mixScratchR;
    std::vector<float> gainScratch;

    // Knob gain. Message writes, audio reads.
    std::array<std::atomic<float>, maxInputs> levelGain;

    // Same split as levels: atomic in, audio applies.
    ModulatableParam outputLevel;
    std::atomic<float> outputGain { 1.0f };
    float appliedOutputGain = 1.0f;

    // Bit 0 muted, bit 1 at next bar.
    // One atomic keeps them consistent.
    static constexpr uint8_t muteBit = 1;
    static constexpr uint8_t atNextBarBit = 2;
    std::array<std::atomic<uint8_t>, maxInputs> muteCommand {};

    // Message thread only.
    std::array<bool, maxInputs> nextMuteAtBar {};

    // Last applied. Audio thread, except prepareToPlay
    // and muteApplied's cross-thread read.
    std::array<float, maxInputs> appliedLevel;
    std::array<std::atomic<bool>, maxInputs> muteApplied {};

    // Audio only. Switch sample, -1 none.
    std::array<int, maxInputs> muteSwitchAt;

    // Arm flags: message writes, audio reads.
    // Declared before channelTakes, to outlive its writers.
    std::array<std::atomic<bool>, maxInputs> recordArmed {};
    juce::TimeSliceThread takeWriterThread { "Mixer recorder" };
    std::array<StereoTakeWriter, maxInputs> channelTakes;
    double currentSampleRate = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerProcessor)
};

} // namespace loom
