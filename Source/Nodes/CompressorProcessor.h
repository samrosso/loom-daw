#pragma once

#include "KeyInputNode.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>

namespace loom
{

/** Stereo in -> stereo out dynamics compressor backing NodeKind::Compressor.

    DESIGN NOTE, hand-rolled ballistics: previously wrapped
    juce::dsp::Compressor<float> directly, but that class exposes neither a
    Peak/RMS detector switch nor a gain-reduction readout, and has no way to
    steer its internal envelope from a signal other than the one it's also
    applying gain to - all three needed for the sidechain input, the Detect
    param, and the GR visualizer added alongside this comment. Replaced with
    a small hand-rolled detector-plus-gain-computer (attack/release one-pole
    envelope over the chosen detector signal -> a standard soft-adjacent
    static compression curve -> a smoothed dB gain applied to the real main
    signal) so all three features share one obviously-correct signal path
    instead of trying to puppet an opaque library ballistics filter with a
    substituted input. Threshold/Ratio/Attack/Release/Detect are pushed into
    plain atomics once per block, matching this file's own prior convention;
    only the final applied gain (computed per-sample, like the old
    juce::dsp::Compressor did internally) and Makeup Gain need per-sample
    smoothing to avoid zippering.

    DESIGN NOTE, sidechain bus: a second, always-enabled input bus
    ("Sidechain", BusesProperties' second .withInput()) rather than the
    plugin path's disabled-by-default toggle (GraphModel::
    setPluginBusEnabled) - a compressor's sidechain is either wired or
    silent, nothing to hide/show a port for, so there's no need for that
    mechanism's enable/disable dance. ProjectController::buildDescriptor
    declares its port unconditionally, same as any other always-present
    port. GraphModel::audioChannelRangeForPort needed no changes to support
    this: it already assigns each audio port a contiguous channel range by
    walking NodeDescriptor::ports in declaration order, and JUCE numbers a
    processor's channels contiguously by bus index, so as long as "Audio In"
    is declared before "Sidechain" (main bus 0 before bus 1) the two agree
    with no bus-index concept needed anywhere in GraphModel - the same
    discovery ProjectController::buildPluginAudioPorts' own DESIGN NOTE
    already documented for the plugin case. Detection reads Sidechain only
    while a cable is plugged into it (KeyInputNode, pushed by GraphModel),
    so an unwired Compressor detects on its main input exactly as before
    this feature existed, and a wired key that goes silent between hits
    means "nothing to duck", not "detect on yourself".

    DESIGN NOTE, detection mode: Detect (Peak/RMS) selects what the envelope
    follower tracks - Peak follows the detector signal's instantaneous
    rectified value (fast, transient-sensitive, the old juce::dsp::Compressor
    behaviour), RMS follows a ~300ms-integrated running-mean-square (matches
    LevelTapProcessor::rmsLevel's own smoothing window for consistency with
    the rest of the app's metering), a slower, more "average loudness"-driven
    response typical of program-material bus compression. */
class CompressorProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // CompressorTraits' Sidechain port.
    static constexpr PortId sidechainPortId = 2;
    PortId keyInputPortId() const noexcept override { return sidechainPortId; }

    static constexpr uint32_t thresholdParamId = 1;
    static constexpr uint32_t ratioParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t makeupGainParamId = 5;
    // Makeup Gain is dB - see DecibelRange.
    static constexpr DecibelRange makeupGainRange { 0.0f, 24.0f, false };
    static constexpr uint32_t detectionModeParamId = 6;

    enum class DetectionMode { Peak = 0, Rms = 1 };

    CompressorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread-safe poll of this compressor's current gain reduction,
    // in dB (always >= 0 - 0 means unity, no reduction happening right now).
    // Plain audio-thread-written/message-thread-read atomic, same "phase
    // readout" shape LfoProcessor::getCurrentPhase() already established -
    // see that class's own DESIGN NOTE for why this doesn't need
    // ModulationRouter's stable-cell lifetime protection: nothing holds a
    // raw pointer to it across a block boundary, ProjectController::
    // pollAllNodeState()'s Compressor scan re-resolves the live processor by
    // NodeId on every poll instead. Purely a UI-visualizer readout
    // (ui/src/nodes/CompressorNode.tsx); never read by any DSP path.
    float getCurrentGainReductionDb() const noexcept { return currentGainReductionDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Compressor"; }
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
    ModulatableParam makeupGain { 1.0f };
    // The gain-computer's own dB output, smoothed per-sample - this IS the
    // attack/release ballistics (a one-pole toward the static curve's
    // target, attack when reducing further, release when recovering), same
    // role juce::dsp::Compressor's internal BallisticsFilter played before.
    float smoothedGainDb = 0.0f;
    // RMS detector's running mean-square (pre-sqrt) - only advanced when
    // Detect == Rms.
    float rmsEnvelope = 0.0f;

    std::atomic<float> thresholdDb { -18.0f };
    std::atomic<float> ratio { 4.0f };
    std::atomic<float> attackMs { 10.0f };
    std::atomic<float> releaseMs { 100.0f };
    std::atomic<int> detectionMode { 0 };   // DetectionMode, stored as int for atomic<>

    std::atomic<float> currentGainReductionDb { 0.0f };   // see getCurrentGainReductionDb()

    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompressorProcessor)
};

} // namespace loom
