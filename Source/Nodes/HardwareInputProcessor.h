#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "../Graph/HardwareInputBus.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/**
    A source node for the audio device's input channels, backing
    NodeKind::HardwareInput. No inputs; one stereo "Audio Out".

    The device itself is the global Settings > Audio input device. Each node
    picks which of that device's channels it reads with its stepped Channel
    param, so several Hardware Input nodes can take different channels of
    one interface. A stereo choice reads a channel pair; a mono choice reads
    one channel onto both sides. A channel the device does not have, or no
    input device at all, renders silence.

    Channel encoding (one stepped param, so a pick is one undo step):
    0 .. stereoChoices-1 is the pair (2k, 2k+1); stereoChoices and up is mono
    channel (index - stereoChoices). Labels are built frontend-side from the
    device's channel names (HardwareInputNode.tsx).

    DESIGN NOTE - a separate kind from NodeKind::Input: that older kind is a
    bare AudioGraphIOProcessor(audioInputNode) that passes every graph input
    through and is still what the renderer tests use for "the graph's own
    input". This node reads the device through HardwareInputBus instead,
    so it can choose channels and never sees the pass buffer.

    Gain is a modulatable dB trim. The meter reads post-gain, the same
    LevelTapProcessor ballistics RecorderProcessor uses, so a node shows
    input level with no cable attached.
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

    // The (left, right) device channels a Channel index reads. Out-of-range
    // indices clamp into the table.
    struct ChannelPair { int left; int right; };
    [[nodiscard]] static ChannelPair channelsForChoice (int choice) noexcept;

    HardwareInputProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    [[nodiscard]] float getPeakLevel() const noexcept { return peakLevel.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Whether the last pass found every channel it wanted on the bus.
    // False with no input device, or a choice past the device's channels.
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
