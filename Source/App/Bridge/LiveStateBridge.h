#pragma once

#include "BridgeModule.h"

#include <optional>
#include <unordered_set>

namespace loom
{

/*  The 30Hz readouts every live node draws: edge meters, modulated knob
    values, LFO/Envelope phases, switch highlights, playheads, analyzers,
    meters and recorder states. Pushes only what the canvas can currently
    see once it reports that (setLiveVisibility). */
class LiveStateBridge final : public BridgeModule
{
public:
    explicit LiveStateBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;
    void projectChanged (ProjectChange) override;

private:
    // setLiveVisibility({ nodes, edges }): which nodes and edges the canvas
    // can currently see (ui/src/live/visibility.ts). Stored in
    // liveVisibility below and consulted by the bulky per-node and per-edge
    // tick pushes, so a zoomed-in view stops paying to serialise and script
    // the readouts of nodes nobody can see. A null argument, or anything that
    // isn't that object, clears it back to "send everything".
    juce::var handleSetLiveVisibility (const juce::Array<juce::var>& args);

    // What the canvas can see, as last reported by setLiveVisibility. Empty
    // (the default, and the state after a page reload or a project load)
    // means unknown, so every push goes out. Present, it filters ONLY the
    // per-edge meter-update and the per-node Filter spectrum, Meter node,
    // Compressor gain reduction and Lfo/Envelope/CurveLfo phase pushes,
    // before they are serialised. Everything else stays unfiltered: a
    // modulation source can drive a visible knob from an invisible node, and
    // transport, MIDI, recorder, switch and plugin state are small or read
    // from anywhere. Analysis and polling on the audio side are untouched;
    // this only decides what is sent. Message thread only, like the tick.
    struct LiveVisibility
    {
        std::unordered_set<NodeId> nodes;
        std::unordered_set<EdgeId> edges;
    };
    std::optional<LiveVisibility> liveVisibility;

    // Set when the visible set changes, so the next tick sends the Filter
    // spectrum even if it falls on a skipped half-rate tick.
    bool forceFilterSpectrumNextTick = false;

    [[nodiscard]] bool isNodeLive (NodeId id) const noexcept
    {
        return ! liveVisibility.has_value() || liveVisibility->nodes.count (id) != 0;
    }

    [[nodiscard]] bool isEdgeLive (EdgeId id) const noexcept
    {
        return ! liveVisibility.has_value() || liveVisibility->edges.count (id) != 0;
    }

    // §6.1's "meter-update" push event, previously unimplemented (see
    // docs/agents/architecture.md's §4 note) — the canvas's per-wire level
    // visualizer. Same 30Hz timerCallback cadence and "push unconditionally,
    // no diffing" shape as pushTransportPositionEvent above; see
    // ProjectController::pollEdgeMeters's own doc comment for why levels
    // aren't diffed the way param-changed/plugin-crashed are.
    void pushMeterUpdateEvent();

    // Modulation system: §5's "no visual change on the knob when
    // modulating" gap — see ProjectController::ModulatedValueChange's own
    // comment. Same 30Hz/array-shaped/no-diffing precedent as
    // pushMeterUpdateEvent just above.
    void pushModulationUpdateEvent (const std::vector<ProjectController::ModulatedValueChange>& changes);

    // LFO waveform visualizer (ui/src/nodes/LfoNode.tsx): every live LFO
    // node's current cycle position — see ProjectController::LfoPhaseChange's
    // own comment. Same 30Hz/array-shaped/no-diffing precedent as
    // pushModulationUpdateEvent just above.
    void pushLfoPhaseUpdateEvent (const std::vector<ProjectController::LfoPhaseChange>& changes);

    // ADSR envelope visualizer (ui/src/nodes/EnvelopeNode.tsx): every live
    // Envelope node's current cycle position — see ProjectController::
    // EnvelopePhaseChange's own comment. Same 30Hz/array-shaped/no-diffing
    // precedent as pushLfoPhaseUpdateEvent just above.
    void pushEnvelopePhaseUpdateEvent (const std::vector<ProjectController::EnvelopePhaseChange>& changes);

    // Curve LFO waveform visualizer (ui/src/nodes/CurveLfoNode.tsx): every
    // live CurveLfo node's current cycle position — see ProjectController::
    // CurveLfoPhaseChange's own comment. Same 30Hz/array-shaped/no-diffing
    // precedent as pushLfoPhaseUpdateEvent just above.
    void pushCurveLfoPhaseUpdateEvent (const std::vector<ProjectController::CurveLfoPhaseChange>& changes);

    // Noise scope (ui/src/nodes/NoiseNode.tsx): every live NoiseModulator
    // node's scrolling window, see ProjectController::NoiseScopeChange.
    void pushNoiseScopeUpdateEvent (const std::vector<ProjectController::NoiseScopeChange>& changes);

    // MidiSwitch active/pending-input highlight (ui/src/nodes/
    // MidiSwitchNode.tsx): every live MidiSwitch node's currently-resolved
    // active input and any still-pending manual queue — see
    // ProjectController::MidiSwitchStateChange's own comment. Same
    // 30Hz/array-shaped/no-diffing precedent as pushLfoPhaseUpdateEvent
    // just above.
    void pushMidiSwitchUpdateEvent (const std::vector<ProjectController::MidiSwitchStateChange>& changes);

    // AudioSwitch active/pending-input highlight (ui/src/nodes/
    // AudioSwitchNode.tsx) — pushMidiSwitchUpdateEvent's exact analogue.
    void pushAudioSwitchUpdateEvent (const std::vector<ProjectController::AudioSwitchStateChange>& changes);

    // Sampler waveform visualizer (ui/src/nodes/SamplerNode.tsx): every live
    // Sampler node's current playback position — see ProjectController::
    // SamplerPlaybackChange's own comment. Same 30Hz/array-shaped/no-diffing
    // precedent as pushLfoPhaseUpdateEvent just above.
    void pushSamplerPlaybackEvent (const std::vector<ProjectController::SamplerPlaybackChange>& changes);

    // MIDI Clock pulse LED (ui/src/nodes/MidiClockNode.tsx): every live
    // MIDI Clock's LED state, see ProjectController::MidiClockLedChange.
    // Full rate, so a fast clock still blinks.
    void pushMidiClockLedEvent (const std::vector<ProjectController::MidiClockLedChange>& changes);

    // MIDI to Control value bars (ui/src/nodes/MidiToControlNode.tsx):
    // every visible node's five output values, see loom::MidiToControlChange.
    void pushMidiToControlEvent (const std::vector<MidiToControlChange>& changes);

    // MIDI Transpose / MIDI Velocity note markers (ui/src/nodes/
    // MidiTransposeNode.tsx, MidiVelocityNode.tsx): every visible node's
    // Note Ons since the last tick, see loom::MidiNoteActivityChange.
    void pushMidiNoteActivityEvent (const std::vector<MidiNoteActivityChange>& changes);

    // Looper transport readout (ui/src/nodes/LooperNode.tsx): every live
    // Looper's state, play head and length, see loom::LooperState.
    void pushLooperEvent (const std::vector<LooperState>& states);

    // AudioLoop compact-node playhead (ui/src/nodes/AudioLoopNode.tsx):
    // every live AudioLoop node's current local-beat position — see
    // ProjectController::AudioLoopPlaybackChange's own comment. Same
    // 30Hz/array-shaped/no-diffing precedent as pushLfoPhaseUpdateEvent
    // just above.
    void pushAudioLoopPlaybackEvent (const std::vector<ProjectController::AudioLoopPlaybackChange>& changes);

    // Sequencer step playhead (ui/src/nodes/SequencerNode.tsx): every live
    // Sequencer node's live pattern anchor — see ProjectController::
    // SequencerAnchorChange's own comment. Same 30Hz/array-shaped/no-diffing
    // precedent as pushLfoPhaseUpdateEvent just above.
    void pushSequencerAnchorEvent (const std::vector<ProjectController::SequencerAnchorChange>& changes);

    // "drum-kit-update": per live Drum Kit, per pad, the trigger counter,
    // last velocity and playback fraction, see DrumKitPadChange. Every
    // tick, no diffing, like the Sampler's playhead push.
    void pushDrumKitUpdateEvent (const std::vector<DrumKitPadChange>& changes);

    // Compressor gain-reduction meter (ui/src/nodes/CompressorNode.tsx):
    // every live Compressor node's current gain reduction in dB — see
    // ProjectController::CompressorGainReductionChange's own comment. Same
    // 30Hz/array-shaped/no-diffing precedent as pushLfoPhaseUpdateEvent
    // just above.
    void pushCompressorGainReductionEvent (const std::vector<ProjectController::CompressorGainReductionChange>& changes);

    // Filter spectrum-analyzer overlay (ui/src/nodes/FilterNode.tsx): every
    // live Filter node's low-res pre- and post-filter spectra — see
    // ProjectController::FilterSpectrumChange's own comment. Same 30Hz/
    // array-shaped/no-diffing precedent as pushLfoPhaseUpdateEvent just
    // above, each entry itself carrying two fixed-length band arrays.
    void pushFilterSpectrumEvent (const std::vector<ProjectController::FilterSpectrumChange>& changes);

    // Parametric EQ analyzer (ui/src/nodes/ParametricEqNode.tsx): every live
    // EQ node's post-EQ spectrum — see ProjectController::
    // ParametricEqSpectrumChange. Sent on the same half-rate ticks as
    // pushFilterSpectrumEvent, for the same reason.
    void pushParametricEqSpectrumEvent (const std::vector<ProjectController::ParametricEqSpectrumChange>& changes);

    // Vocoder band display (ui/src/nodes/VocoderNode.tsx): every live
    // Vocoder's band envelopes — see ProjectController::VocoderBandChange.
    // Full rate: the bars track speech, which half rate visibly lags.
    void pushVocoderBandEvent (const std::vector<ProjectController::VocoderBandChange>& changes);

    // Arpeggiator step display (ui/src/nodes/ArpeggiatorNode.tsx): every
    // live Arpeggiator's held notes and current step — see ProjectController::
    // ArpeggiatorChange. Full rate, it is a playhead.
    void pushArpeggiatorStateEvent (const std::vector<ProjectController::ArpeggiatorChange>& changes);

    // Granular grain display (ui/src/nodes/GranularNode.tsx): every live
    // Granular node's sounding grains and, in Live mode, its ring's peak
    // history - see ProjectController::GranularChange. Full rate.
    void pushGranularStateEvent (const std::vector<ProjectController::GranularChange>& changes);

    // Pitch Tracker readout and trail (ui/src/nodes/PitchTrackerNode.tsx):
    // every live Pitch Tracker's current reading and the analysis hops since
    // the last tick - see ProjectController::PitchTrackerChange. Full rate.
    void pushPitchTrackerStateEvent (const std::vector<ProjectController::PitchTrackerChange>& changes);

    // Envelope Follower level history (ui/src/nodes/EnvelopeFollowerNode.tsx):
    // every live Envelope Follower's display hops since the last tick - see
    // EnvelopeFollowerChange. Full rate; a stopped device sends an identical
    // payload, which PushEventBatch drops.
    void pushEnvelopeFollowerEvent (const std::vector<EnvelopeFollowerChange>& changes);

    // Stereo Utility goniometer and correlation (ui/src/nodes/
    // StereoUtilityNode.tsx): every live Stereo Utility's output readings,
    // see StereoUtilityChange. Full rate, filtered by node.
    void pushStereoUtilityEvent (const std::vector<StereoUtilityChange>& changes);

    // Meter node Level-view data (ui/src/nodes/MeterNode.tsx): every live
    // NodeKind::Meter node's own MeterProcessor readings — see
    // ProjectController::MeterNodeChange's own comment for why this
    // deliberately carries fewer fields than the design spec's eventual
    // full "meter-node-update" wire format. Same 30Hz/array-shaped/
    // no-diffing precedent as pushFilterSpectrumEvent just above.
    void pushMeterNodeUpdateEvent (const std::vector<ProjectController::MeterNodeChange>& changes);

    // Saturation meters and transfer display (ui/src/nodes/SaturationNode.tsx):
    // see ProjectController::SaturationStateChange/SaturationCurveChange. The
    // curves ride their own event so PushEventBatch drops them on every tick
    // where no curve changed.
    void pushSaturationStateEvent (const std::vector<ProjectController::SaturationStateChange>& changes);
    void pushSaturationCurveEvent (const std::vector<ProjectController::SaturationCurveChange>& changes);

    // Recorder readout (ui/src/nodes/RecorderNode.tsx): every live Recorder
    // node's armed/recording state, elapsed record time, and Peak/RMS
    // meter — see ProjectController::RecorderState's own comment. Same
    // 30Hz/array-shaped/no-diffing precedent as pushLfoPhaseUpdateEvent
    // just above.
    void pushRecorderStateEvent (const std::vector<ProjectController::RecorderState>& states);

    // Hardware Input meter (ui/src/nodes/HardwareInputNode.tsx): post-gain
    // Peak/RMS and whether the chosen channels exist. Same 30Hz shape as
    // pushRecorderStateEvent just above.
    void pushHardwareInputStateEvent (const std::vector<ProjectController::HardwareInputState>& states);

    // Mixer record buttons: per-channel recording/waiting-for-bar masks -
    // see ProjectController::MixerRecordState. Same 30Hz shape as
    // pushRecorderStateEvent just above.
    void pushMixerRecordStateEvent (const std::vector<ProjectController::MixerRecordState>& states);

    // MidiRecorder readout (ui/src/nodes/MidiRecorderNode.tsx): every live
    // MidiRecorder node's armed/recording state, elapsed capture time, and
    // live event counter — see ProjectController::MidiRecorderState's
    // own comment. Same 30Hz/array-shaped/no-diffing precedent as
    // pushRecorderStateEvent just above.
    void pushMidiRecorderStateEvent (const std::vector<ProjectController::MidiRecorderState>& states);

    // Resampler readout (ui/src/nodes/ResamplerNode.tsx): every live
    // Resampler node's armed/capturing state, elapsed capture beats, Peak/
    // RMS meter, overrun flag, live waveform's cheap scalars, section
    // count/selection, and playback position — see
    // ProjectController::ResamplerLiveState's own comment. Same 30Hz/
    // array-shaped/no-diffing precedent as pushRecorderStateEvent above.
    void pushResamplerStateEvent (const std::vector<ProjectController::ResamplerLiveState>& states);

    JUCE_DECLARE_NON_COPYABLE (LiveStateBridge)
};

} // namespace loom
