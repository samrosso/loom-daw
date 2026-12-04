#pragma once

#include "KeyInputNode.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/** Stereo in (+ stereo Sidechain) -> stereo out noise gate and downward
    expander backing NodeKind::Gate.

    Mode picks the gain computer; everything else is shared:
      Gate      opens at Threshold, closes at Threshold - Hysteresis once
                Hold has run out, and attenuates by Range while closed.
      Expander  below Threshold, every dB under it is pushed down by
                (Ratio - 1) more dB, capped at Range. Hold keeps it at unity
                for a while after the level last crossed Threshold.
                Hysteresis does not apply.
    The target gain is then smoothed in the linear domain: Attack while the
    gain rises (opening), Release while it falls. Release is the time to
    reach -60 dB of the remaining distance, same one-pole shape as
    CompressorProcessor.

    DESIGN NOTE, detector: the stereo-linked peak of the detector bus runs
    through an instant-attack peak follower that falls 60 dB in 50 ms before
    the threshold test. A raw per-sample |x| dips to zero at every zero
    crossing, which with Hold at 0 would chatter the gate shut every half
    cycle and ripple the Expander's gain at twice the signal frequency. At
    440 Hz the follower ripples about 1.4 dB; at 100 Hz about 6 dB, which
    Hysteresis and Hold absorb. The cost is a slower close: a -6 dBFS tone
    takes ~22 ms to fall 27 dB before Hold even starts.

    DESIGN NOTE, sidechain bus: same always-present second input bus as
    CompressorProcessor. Detection reads Sidechain while a cable is plugged
    into it, even when that key is silent (the gate then stays shut), and
    the main input while unwired. See KeyInputNode. */
class GateProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // GateTraits' Sidechain port.
    static constexpr PortId sidechainPortId = 2;
    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    static constexpr uint32_t thresholdParamId = 1;
    static constexpr uint32_t rangeParamId = 2;
    static constexpr uint32_t ratioParamId = 3;
    static constexpr uint32_t attackParamId = 4;
    static constexpr uint32_t holdParamId = 5;
    static constexpr uint32_t releaseParamId = 6;
    static constexpr uint32_t hysteresisParamId = 7;
    static constexpr uint32_t modeParamId = 8;

    enum class Mode { Gate = 0, Expander = 1 };

    static constexpr float detectorReleaseSeconds = 0.05f;

    GateProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Peak gain reduction over the last block, dB, >= 0. Same plain atomic
    // readout as CompressorProcessor::getCurrentGainReductionDb.
    float getCurrentGainReductionDb() const noexcept { return currentGainReductionDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Gate"; }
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
    std::atomic<float> thresholdDb { -40.0f };
    std::atomic<float> rangeDb { 80.0f };
    std::atomic<float> ratio { 2.0f };
    std::atomic<float> attackMs { 1.0f };
    std::atomic<float> holdMs { 50.0f };
    std::atomic<float> releaseMs { 200.0f };
    std::atomic<float> hysteresisDb { 3.0f };
    std::atomic<int> mode { 0 };   // Mode, stored as int for atomic<>

    std::atomic<float> currentGainReductionDb { 0.0f };

    double currentSampleRate = 44100.0;

    // Audio-thread state.
    float detectorEnvelope = 0.0f;
    float gain = 1.0f;
    bool open = false;
    int holdRemaining = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GateProcessor)
};

} // namespace loom
