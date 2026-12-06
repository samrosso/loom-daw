#pragma once

#include "ArrangementLane.h"
#include "ModulatableParam.h"
#include "SwitchChangeReporter.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SwitchSequence.h"
#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace loom
{

struct SourceValueBlock;

/**
    Audio source switcher, NodeKind::AudioSwitch.
    One ordinary processor, unlike MidiSwitch's node cluster.
    Mode logic ports MidiSwitchOutputProcessor.
    Switches use an equal-power rail crossfade.
*/

// Growable stereo inputs. Ids never renumber.
// Port ids are unique per direction only.
//
// ModSwitch: same scheduling, Control I/O.
// Inputs are hidden router-fed params.
// Rails glide linearly. Output renders while stopped.
class AudioSwitchProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class Signal { Audio, Control };

    static constexpr int maxInputs = 8;    // matches MidiSwitchState::maxInputs
    static constexpr int minInputs = 1;    // matches MidiSwitchState::minInputs

    static constexpr PortId audioOutPortId = 9;   // Control Out in Signal::Control
    static constexpr PortId triggerInPortId = 10;

    // Control input N feeds param 100 + N.
    static constexpr uint32_t inputParamBase = 100;
    static constexpr uint32_t inputParamId (PortId inputPort) noexcept { return inputParamBase + inputPort; }
    static constexpr bool isInputParamId (uint32_t paramId) noexcept
    {
        return paramId > inputParamBase && paramId <= inputParamBase + (uint32_t) maxInputs;
    }

    // Shared by buildDescriptor and addAudioSwitchInput.
    [[nodiscard]] static PortDescriptor makeControlInputPort (PortId inputPort, const juce::String& name)
    {
        return { inputPort, name, PortKind::Control, PortDirection::In, 0 };
    }
    [[nodiscard]] static ParamDescriptor makeControlInputParam (PortId inputPort, const juce::String& name)
    {
        ParamDescriptor in { inputParamId (inputPort), name, 0.0f, { -1.0f, 1.0f }, false };
        in.mappedControlPort = inputPort;
        return in;
    }

    static constexpr uint32_t modeParamId = 1;

    // The raw value IS the grid in beats.
    static constexpr uint32_t gridDivisionParamId = 2;

    // Default 8ms: click-free yet feels instant. 0 cuts.
    static constexpr double crossfadeSeconds = 0.008;   // the default
    static constexpr uint32_t fadeMsParamId = 3;
    static constexpr float defaultFadeMs = 8.0f;
    static constexpr float maxFadeMs = 4000.0f;

    // Shared with ProjectState's load-time repair.
    [[nodiscard]] static ParamDescriptor makeFadeParam (const juce::String& name = "Fade")
    {
        ParamDescriptor fade { fadeMsParamId, name, defaultFadeMs, { 0.0f, maxFadeMs }, true };
        fade.resetValue = defaultFadeMs;
        return fade;
    }

    explicit AudioSwitchProcessor (Signal signal = Signal::Audio);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return isInputParamId (paramId); }
    void setParamModulated (uint32_t paramId, int mode) override;

    [[nodiscard]] Signal getSignal() const noexcept { return signal; }

    // Control Out cell, owned by the router.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Message thread. `inputPorts` is in declaration order.
    void setSwitchState (AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                         const std::vector<AudioSwitchRotationStep>& rotation,
                         const std::vector<AudioSwitchInputWeight>& weights,
                         const std::vector<PortId>& inputPorts);

    // Message thread.
    void queueInput (PortId inputPort) noexcept;

    // Message thread. Picked up next block.
    void setArrangementLane (const ArrangementLaneSnapshot& lane) noexcept { arrangementLane.publish (lane); }

    // Automation record.
    [[nodiscard]] SwitchChangeReporter& getChangeReporter() noexcept { return changeReporter; }

    // Message-thread polls of atomics.
    [[nodiscard]] PortId getActiveInput() const noexcept
    {
        return activeInput.load (std::memory_order_relaxed);
    }
    [[nodiscard]] PortId getPendingInput() const noexcept
    {
        return pendingInput.load (std::memory_order_relaxed);
    }
    // Sequence mode's live state, see MidiSwitchOutputProcessor::isSequenceLive.
    [[nodiscard]] bool isSequenceLive() const noexcept
    {
        return sequenceLiveFlag.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return signal == Signal::Control ? "ModSwitch" : "AudioSwitch"; }
    double getTailLengthSeconds() const override { return 0.0; }

    // Real MIDI pin: Trigger In.
    bool acceptsMidi() const override { return true; }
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
    static BusesProperties busesFor (Signal signalKind);

    const Signal signal;

    // Indexed `port - 1`. All advance every sample.
    std::array<ModulatableParam, maxInputs> controlInputs {};
    SourceValueBlock* outputCell = nullptr;

    // Until the first Control block, moveTo() snaps.
    bool controlOutputLive = false;

    // One switch landing inside a block, at its sample offset. Port 0 is Off.
    struct SwitchEvent { int sampleOffset; PortId port; };

    // Signal::Control's render: applies `events`, mixes the rails over
    // controlInputs, writes outputCell. Audio thread only.
    void renderControl (int numSamples, const SwitchEvent* events, int eventCount) noexcept;

    // For inaudible switches: audio snaps, Control glides.
    void moveTo (PortId port) noexcept;

    // Mode, grid, steps, weights and inputs.
    // Handed to the audio thread via TripleBuffer.
    struct ScheduleSnapshot
    {
        static constexpr int maxRotationSteps = 32;

        AudioSwitchMode mode = AudioSwitchMode::Manual;
        double gridLengthBeats = 4.0;

        struct RotationStep { PortId inputPort = 0; double lengthBeats = 4.0; };
        std::array<RotationStep, maxRotationSteps> rotation {};
        int rotationCount = 0;

        struct InputWeight { PortId inputPort = 0; float weight = 1.0f; };
        std::array<InputWeight, maxInputs> weights {};
        int weightCount = 0;

        std::array<PortId, maxInputs> inputPorts {};
        int inputPortCount = 0;
    };

    TripleBuffer<ScheduleSnapshot> schedules;   // message writes, audio reads.
    ScheduleSnapshot lastSchedule;              // message thread only.

    void publishSchedule (const ScheduleSnapshot& next) noexcept;

    // 0 = nothing queued.
    std::atomic<uint32_t> manualQueue { 0 };

    // Audio thread only, as in MidiSwitchOutputProcessor.
    bool scheduleResetPending = true;   // set by prepareToPlay
    PortId currentActiveInput = 0;
    int triggerStepIndex = -1;
    bool sequenceLive = false;
    AudioSwitchMode lastSeenMode = AudioSwitchMode::Manual;
    std::atomic<bool> sequenceLiveFlag { false };

    // Armed Trigger step, audio thread. -1 = none.
    int triggerArmedStepIndex = -1;

    juce::Random random;
    bool wasPlayingLastBlock = false;
    double currentSampleRate = 44100.0;

    std::atomic<PortId> activeInput { 0 };
    std::atomic<PortId> pendingInput { 0 };

    // Latched per block so retargets share one window.
    std::atomic<float> fadeSeconds { static_cast<float> (crossfadeSeconds) };
    double fadeSecondsThisBlock = crossfadeSeconds;   // audio thread only

    // One crossfade rail; input 0 is idle.
    // Holds PHASE, not gain. Three rails let a third switch retarget.
    struct Rail
    {
        PortId port = 0;
        juce::SmoothedValue<float> phase;
        bool risingToOne = false;
    };
    static constexpr int numRails = 3;
    std::array<Rail, numRails> rails;

    // Both laws satisfy `gain(rising, p) == gain(falling, 1 - p)`.
    [[nodiscard]] float railGain (const Rail& rail) const noexcept;

    // Eventless block with at most one settled rail. False if not applicable.
    bool renderSettledBlock (juce::AudioBuffer<float>& buffer, int numSamples) noexcept;

    // Next input for manual queue, Random or Manual.
    [[nodiscard]] PortId resolveNextInput (const ScheduleSnapshot& schedule) noexcept;

    // Sequence step at `ppq`.
    // An empty list walks all inputs.
    [[nodiscard]] PortId sequenceInputAt (const ScheduleSnapshot& schedule, double ppq, double* stepEndBeat = nullptr) const noexcept;

    // Crossfades toward `next` from current rail state.
    // No-op if active or 0. Audio thread.
    void switchActiveInput (PortId next) noexcept;

    // Hard reset when a fade is meaningless. Audio thread.
    void snapRailsTo (PortId port) noexcept;

    // --- Arrangement panel, audio only but the exchange ---
    ArrangementLaneExchange arrangementLane;
    ArrangementLaneFollower laneFollower;
    PlayheadJumpDetector jumpDetector;
    SwitchChangeReporter changeReporter;
    PortId lastNonOffInput = 0;   // see MidiSwitchOutputProcessor

    // A landed Stop pick. Audio thread.
    bool stoppedByUser = false;

    // Fades to silence with no new rail.
    // No-op when already Off.
    void switchToSilence() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioSwitchProcessor)
};

// True for a switchable input port.
// Id range excludes "mod" ports above Trigger In.
[[nodiscard]] inline bool isSwitchableAudioSwitchInputPort (const PortDescriptor& port) noexcept
{
    if (port.direction != PortDirection::In)
        return false;
    if (port.kind == PortKind::Audio)
        return true;
    return port.kind == PortKind::Control && port.id >= 1 && port.id <= (PortId) AudioSwitchProcessor::maxInputs;
}

// See midiSwitchGridFractionFromParams.
[[nodiscard]] inline std::pair<int, int> audioSwitchGridFractionFromParams (const std::vector<ParamDescriptor>& params) noexcept
{
    for (const auto& param : params)
    {
        if (param.id == AudioSwitchProcessor::gridDivisionParamId)
            return { juce::jmax (1, static_cast<int> (std::lround (param.defaultValue * 4.0f))), 4 };
    }

    return { 1, 4 };
}

} // namespace loom
