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
    An audio source switcher, backing NodeKind::AudioSwitch — several
    growable stereo Audio-In ports, one stereo Audio Out port, plus one
    fixed non-removable "Trigger In" MIDI port, crossfading between
    whichever one input is currently "active," switched on a musical grid
    boundary (Manual/Random), a Sequence step position, or a real MIDI
    signal (Trigger). See
    GraphTypes.h's NodeKind::AudioSwitch comment for why this is a SINGLE
    ordinary AudioProcessor rather than MidiSwitch's multi-graph-node/
    shared_ptr-state cluster: audio ports already have a native "several
    simultaneous ports on one processor" mechanism
    (GraphModel::audioChannelRangeForPort), and this node's one real MIDI
    pin (Trigger In) is exactly what AudioProcessorGraph already grants
    every node for free — neither of MidiSwitch's own constraints applies
    here. Mode-resolution logic (manual queue / Sequence / Random / Trigger
    priority, grid-boundary detection, Stop/Play step-pointer reset) is a
    straight port of MidiSwitchOutputProcessor's own — see that class's
    comment for the shared rationale, not repeated here.

    The one genuinely new mechanism this node needs that MidiSwitch never
    did: a switch between two AUDIO signals can click unless smoothed
    (MidiSwitch's forced-note-off has no audio analogue — there's no
    "stuck note" to silence, only a discontinuous waveform jump to avoid).
    See the Rail struct and switchActiveInput() below for the two-rail
    equal-power crossfade this uses instead.
*/

// Bus/port/id layout: growable Audio-In ports at ids [1, maxInputs], each
// stereo, mapped to channel pair ((id-1)*2, (id-1)*2+1) of one fixed-width
// discrete input bus (GraphModel::audioChannelRangeForPort's own
// NodeKind::AudioSwitch branch derives this straight from the id, the same
// id-derived-not-position-summed scheme GroupInput/GroupOutput already
// established — see that function's comment for why: this node, like
// MidiSwitch, carries Rotation/Weights/active/queued state that references
// a PortId directly and must survive an unrelated input's removal with no
// remap pass, unlike Mixer's own dense/renumbered ids).
//
// audioOutPortId is fixed and non-removable, its own separate channel
// space (the output bus, not a slice of the input bus). triggerInPortId is
// fixed, non-removable, and PortKind::Midi — 10 rather than MidiSwitch's
// own 9, only because 9 is already taken by this node's Audio Out; port
// ids are only ever unique per (id, direction) pair on a given node, an
// existing precedent (see MidiSwitch's own Midi-Out/growable-input id
// overlap).
//
// Signal::Control is NodeKind::ModSwitch ("Mod Clips"): the same scheduling,
// with Control In ports instead of Audio In and a Control Out at the same
// id 9. A Control edge is a ModulationRouter route, never a graph
// connection, so each input is a hidden param (inputParamId (port), never
// shown as a knob) whose Control In port is minted at construction, the
// MathProcessor.h scheme: a cable into it is an ordinary route, delivered
// into controlInputs, starting at full depth (GraphModel::connect). The
// rails glide LINEARLY (rising gain = phase, falling = 1 - phase), so a
// switch between two equal values never bumps and the output never leaves
// the inputs' own range. No rail means 0, so Off and Stop glide to 0. The
// output keeps rendering while the transport is stopped: a held modulation
// value must not drop to 0 on Stop the way audio goes silent.
class AudioSwitchProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class Signal { Audio, Control };

    static constexpr int maxInputs = 8;    // matches MidiSwitchState::maxInputs
    static constexpr int minInputs = 1;    // matches MidiSwitchState::minInputs

    static constexpr PortId audioOutPortId = 9;   // Control Out in Signal::Control
    static constexpr PortId triggerInPortId = 10;

    // Signal::Control: input port N (1..maxInputs) feeds param 100 + N.
    // Clear of Mode/Grid/Fade (1..3) and of kControlSourceQualityParamId.
    static constexpr uint32_t inputParamBase = 100;
    static constexpr uint32_t inputParamId (PortId inputPort) noexcept { return inputParamBase + inputPort; }
    static constexpr bool isInputParamId (uint32_t paramId) noexcept
    {
        return paramId > inputParamBase && paramId <= inputParamBase + (uint32_t) maxInputs;
    }

    // ModSwitch's Control In port and its hidden param for input `inputPort`,
    // shared by the kind's buildDescriptor and GraphModel::addAudioSwitchInput.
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

    // Same contract as MidiSwitchOutputProcessor::gridDivisionParamId —
    // the raw value IS the grid length directly, in beats (continuous, a
    // 3-segment Bars.Beat.16th picker on the UI side), not a stepped index.
    static constexpr uint32_t gridDivisionParamId = 2;

    // Equal-power crossfade window, now the user's "Fade" param (ms).
    // Default 8ms: short enough to read as instantaneous and not smear
    // rhythmic/transient content, long enough to guarantee no click on two
    // uncorrelated, non-zero-crossing-aligned signals (the worst case a hard
    // cut would produce) — see switchActiveInput()'s own comment for the
    // full mechanism. 0ms is a hard cut; up to 4s for long transitions.
    static constexpr double crossfadeSeconds = 0.008;   // the default
    static constexpr uint32_t fadeMsParamId = 3;
    static constexpr float defaultFadeMs = 8.0f;
    static constexpr float maxFadeMs = 4000.0f;

    // The Fade ParamDescriptor, shared by ProjectController::buildDescriptor
    // and ProjectState's load-time repair for nodes saved before it existed.
    // ModSwitch names the same param "Glide".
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
    void setParamModulated (uint32_t paramId, int mode) override;

    [[nodiscard]] Signal getSignal() const noexcept { return signal; }

    // Signal::Control's Control Out. Never owned: a router cell, same
    // lifetime contract as LfoProcessor's.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Message-thread only — mirrors MidiSwitchOutputProcessor::
    // setSwitchState's exact shape and contract. `inputPorts` is every
    // currently-declared Audio-In port id, in declaration order.
    void setSwitchState (AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                         const std::vector<AudioSwitchRotationStep>& rotation,
                         const std::vector<AudioSwitchInputWeight>& weights,
                         const std::vector<PortId>& inputPorts);

    // Message-thread only — GraphModel::queueAudioSwitchInput's hand-off.
    void queueInput (PortId inputPort) noexcept;

    // Message-thread only. Arrangement panel: replaces this node's lane
    // snapshot (see ArrangementLane.h). Picked up at the next audio block.
    void setArrangementLane (const ArrangementLaneSnapshot& lane) noexcept { arrangementLane.publish (lane); }

    // Automation record: active-input changes while a switch take writes.
    [[nodiscard]] SwitchChangeReporter& getChangeReporter() noexcept { return changeReporter; }

    // Message-thread-safe polls, same "plain atomic" precedent
    // MidiSwitchOutputProcessor::getActiveInput/getPendingInput already
    // establish.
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

    // Real, ordinary single MIDI pin (Trigger In) — unlike MidiSwitch's own
    // acceptsMidi()==true, which exists purely to force render ordering
    // between hidden sibling nodes, this processor genuinely reads its own
    // midiMessages block argument in processBlock() below.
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

    // Signal::Control only. One per possible input, indexed port - 1, fed by
    // the router through setParamValue/setParamValueRamp. Every one advances
    // every sample, so a rail picking one up mid-block reads its live value.
    std::array<ModulatableParam, maxInputs> controlInputs {};
    SourceValueBlock* outputCell = nullptr;

    // False until the first Control block renders after prepareToPlay. Until
    // then moveTo() snaps (nothing to glide from); afterwards it glides.
    bool controlOutputLive = false;

    // One switch landing inside a block, at its sample offset. Port 0 is Off.
    struct SwitchEvent { int sampleOffset; PortId port; };

    // Signal::Control's render: applies `events`, mixes the rails over
    // controlInputs, writes outputCell. Audio thread only.
    void renderControl (int numSamples, const SwitchEvent* events, int eventCount) noexcept;

    // A switch the callers made where nothing was audible: a hard snap for
    // audio. Control output is always live (it holds through Stop), so once
    // it has rendered this glides like any other switch.
    void moveTo (PortId port) noexcept;

    // The scheduling/mode half of this node's state — mode, grid division,
    // rotation steps, weights, currently-declared input ports. Handed off
    // through a TripleBuffer exactly like MidiSwitchState's own schedules
    // (message-thread write via setSwitchState()/setParamValue(),
    // audio-thread read each block) — plain members here
    // rather than wrapped in a std::shared_ptr<...State>, since (unlike
    // MidiSwitch) there is only ever one AudioSwitchProcessor instance per
    // node and nothing else needs shared ownership of this state.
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

    TripleBuffer<ScheduleSnapshot> schedules;   // message thread writes, audio thread reads
    ScheduleSnapshot lastSchedule;              // message-thread only, the newest published snapshot

    void publishSchedule (const ScheduleSnapshot& next) noexcept;

    // Manual queue — same "0 (invalid PortId) means nothing queued, plain
    // atomic<uint32_t>" contract MidiSwitchState::manualQueue uses.
    std::atomic<uint32_t> manualQueue { 0 };

    // Audio-thread only — mirrors MidiSwitchOutputProcessor's own
    // scheduleResetPending/triggerStepIndex/sequenceLive/random/
    // wasPlayingLastBlock members exactly; see that class's own comments for
    // what each tracks.
    bool scheduleResetPending = true;   // set by prepareToPlay, as a fresh schedule would
    PortId currentActiveInput = 0;
    int triggerStepIndex = -1;
    bool sequenceLive = false;
    AudioSwitchMode lastSeenMode = AudioSwitchMode::Manual;
    std::atomic<bool> sequenceLiveFlag { false };

    // Audio-thread only: Trigger mode's own "armed" next step - see
    // MidiSwitchOutputProcessor::triggerArmedStepIndex's own comment for the
    // full rationale (this is a straight port). -1 means nothing armed.
    int triggerArmedStepIndex = -1;

    juce::Random random;
    bool wasPlayingLastBlock = false;
    double currentSampleRate = 44100.0;

    std::atomic<PortId> activeInput { 0 };
    std::atomic<PortId> pendingInput { 0 };

    // Fade param: written by setParamValue (message thread, or the
    // modulation pass), latched into fadeSecondsThisBlock once per
    // processBlock so every rail retarget in a block uses one window.
    std::atomic<float> fadeSeconds { static_cast<float> (crossfadeSeconds) };
    double fadeSecondsThisBlock = crossfadeSeconds;   // audio thread only

    // One crossfade rail: which input port it's carrying (0 = idle, this
    // rail isn't contributing anything), a smoothed [0,1] PHASE (not gain
    // directly — see switchActiveInput()'s own comment for why), and
    // whether this rail is heading toward full presence (risingToOne, gain
    // = sin(phase*pi/2)) or fading out (gain = cos(phase*pi/2)). Steady
    // state (no switch in flight): exactly one rail holds
    // {currentActiveInput, phase pinned at 1, risingToOne=true}, the rest
    // are idle. Three rails, fixed-size, no allocation — two rails would
    // bound the design to a single fade-in + fade-out pair, so a third
    // switch landing while both were still in flight had to snap one of
    // them silent (an audible click/"rollback" on rapid Trigger-mode
    // re-triggering). The third rail lets that third switch retarget
    // continuously instead; only a fourth switch inside one crossfade
    // window falls back to snapping the quietest rail (see
    // switchActiveInput()).
    struct Rail
    {
        PortId port = 0;
        juce::SmoothedValue<float> phase;
        bool risingToOne = false;
    };
    static constexpr int numRails = 3;
    std::array<Rail, numRails> rails;

    // A rail's gain at its current phase: equal-power for audio, linear for
    // control. Both satisfy gain(rising, p) == gain(falling, 1 - p), the
    // identity switchActiveInput()'s role flips rely on.
    [[nodiscard]] float railGain (const Rail& rail) const noexcept;

    // Resolves the next active input at a grid crossing — a straight port
    // of MidiSwitchOutputProcessor::resolveNextInput's own priority chain
    // (manual queue first / Random weighted-pick / Manual-mode
    // keep-current), operating on ScheduleSnapshot instead of
    // MidiSwitchScheduleSnapshot. Not used by Sequence or Trigger mode, which
    // resolve their own next input directly in processBlock().
    [[nodiscard]] PortId resolveNextInput (const ScheduleSnapshot& schedule) noexcept;

    // The Sequence step in effect at `ppq`, see SwitchSequence.h. An empty
    // authored list falls back to every declared input for one Quantize
    // length each.
    [[nodiscard]] PortId sequenceInputAt (const ScheduleSnapshot& schedule, double ppq, double* stepEndBeat = nullptr) const noexcept;

    // Retargets the crossfade rails toward `next`, starting a fresh
    // crossfadeSeconds ramp from wherever the rails currently are — see
    // this file's own class comment and the .cpp implementation for the
    // full equal-power mechanism and the rapid-re-queue-mid-fade handling.
    // A no-op if `next` is already active or is 0. Audio-thread only.
    void switchActiveInput (PortId next) noexcept;

    // Hard, non-crossfaded reset of all rails to {port, steady-state} /
    // {idle} — used only for the rare cases where a smooth transition
    // isn't meaningful: the very first sound this node ever produces
    // (nothing to fade from), an active input that got removed out from
    // under a live schedule change, and resuming Play after Stop (nothing
    // was audible a moment ago either way). Audio-thread only.
    void snapRailsTo (PortId port) noexcept;

    // --- Arrangement panel, audio thread only (except the exchange) ---
    ArrangementLaneExchange arrangementLane;
    ArrangementLaneFollower laneFollower;
    PlayheadJumpDetector jumpDetector;
    SwitchChangeReporter changeReporter;
    PortId lastNonOffInput = 0;   // see MidiSwitchOutputProcessor's own

    // Audio-thread only. A landed Stop pick (switchStopPortId), see
    // MidiSwitchOutputProcessor::stoppedByUser's own comment.
    bool stoppedByUser = false;

    // Off segment: the "active input 0" rail state. Flips the incoming rail
    // to fading out over the same crossfadeSeconds, with the same gain
    // continuity switchActiveInput() uses, and starts no new rail: the
    // output fades to silence. Leaving Off is a plain switchActiveInput(),
    // which finds no incoming rail and fades the new input in from an idle
    // one. A no-op when already Off.
    void switchToSilence() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioSwitchProcessor)
};

// True for one of an AudioSwitch node's growable, switchable "Audio In N"
// ports. Unlike MidiSwitch's own isSwitchableMidiSwitchInputPort(), no id
// exclusion is needed here — Trigger In is PortKind::Midi and every
// growable input is PortKind::Audio, so the kind check alone already
// disambiguates them.
// ModSwitch's inputs are Control In ports 1..maxInputs. A "mod" port minted
// on Glide/Fade (GraphModel::setControlTarget, max port id + 1) always sits
// above Trigger In's id 10, so the id range keeps it out.
[[nodiscard]] inline bool isSwitchableAudioSwitchInputPort (const PortDescriptor& port) noexcept
{
    if (port.direction != PortDirection::In)
        return false;
    if (port.kind == PortKind::Audio)
        return true;
    return port.kind == PortKind::Control && port.id >= 1 && port.id <= (PortId) AudioSwitchProcessor::maxInputs;
}

// AudioSwitch's analogue of midiSwitchGridFractionFromParams — identical
// contract and fallback, operating on AudioSwitchProcessor::
// gridDivisionParamId instead of MidiSwitch's own. See that function's own
// comment for the full numerator/denominator-of-a-beat contract.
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
