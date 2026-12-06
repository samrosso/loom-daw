#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "../Graph/HardwareInputBus.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/**
    Device input source, NodeKind::HardwareInput.
    The stepped Channel param picks a pair or mono channel.
    Missing channels render silence.

    DESIGN NOTE: separate from NodeKind::Input, which passes all.
    This reads HardwareInputBus, so it picks channels.

    Meter reads post-gain.
*/
class HardwareInputProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t audioOutPortId = 1;
    static constexpr uint32_t channelParamId = 1;
    static constexpr uint32_t gainParamId = 2;

    static constexpr int stereoChoices = HardwareInputBus::maxChannels / 2;
    static constexpr int monoChoices = HardwareInputBus::maxChannels;
    static constexpr int numChannelChoices = stereoChoices + monoChoices;

    static constexpr DecibelRange gainRange { -60.0f, 24.0f, true };

    // Out-of-range indices clamp.
    struct ChannelPair { int left; int right; };
    [[nodiscard]] static ChannelPair channelsForChoice (int choice) noexcept;

    HardwareInputProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == gainParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // False without a device or the chosen channel.
    [[nodiscard]] bool hasSignalSource() const noexcept { return sourcePresent.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Hardware Input"; }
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
    std::atomic<int> channelChoice { 0 };
    ModulatableParam gain { 1.0f };
    double currentSampleRate = 44100.0;

    std::atomic<float> peakLevel { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };
    std::atomic<bool> sourcePresent { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HardwareInputProcessor)
};

} // namespace loom
