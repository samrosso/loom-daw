#pragma once

#include "BridgeModule.h"

#include <array>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace loom
{

/*  The 30Hz readouts live nodes draw.
    Pushes only what the canvas reports as visible. */
class LiveStateBridge final : public BridgeModule
{
public:
    explicit LiveStateBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;
    void projectChanged (ProjectChange) override;

private:
    // setLiveVisibility({ nodes, edges }). Limits the bulky pushes.
    // null or anything else means send everything.
    juce::var handleSetLiveVisibility (const juce::Array<juce::var>& args);

    // Every edge's meter now, ignoring visibility. For the Control API.
    juce::var handleGetEdgeLevels();

    // Every modulated value now, ignoring visibility. [[node, param, value]].
    juce::var handleGetModulatedValues();

    // Empty means unknown, so everything is sent.
    // Filters only the bulky per-edge and per-node pushes.
    // Others stay: a hidden source can drive a visible knob.
    // Only sending changes, not audio analysis. Message thread only.
    struct LiveVisibility
    {
        std::unordered_set<NodeId> nodes;
        std::unordered_set<EdgeId> edges;
    };
    std::optional<LiveVisibility> liveVisibility;

    // Visible set changed. Send the Filter spectrum next tick.
    bool forceFilterSpectrumNextTick = false;

    [[nodiscard]] bool isNodeLive (NodeId id) const noexcept
    {
        return ! liveVisibility.has_value() || liveVisibility->nodes.count (id) != 0;
    }

    [[nodiscard]] bool isEdgeLive (EdgeId id) const noexcept
    {
        return ! liveVisibility.has_value() || liveVisibility->edges.count (id) != 0;
    }

    // The "meter-update" push for wire level visualizers.
    // Sends only changed rows.
    // A full tick resends all and the page replaces.
    void pushMeterUpdateEvent (bool resyncTick);

    // Last sent row. raw skips the quantiser.
    template <size_t N>
    struct SentRow
    {
        std::array<double, N> raw {};
        std::array<double, N> q {};
        bool seen = false;
    };
    struct SentEdge
    {
        SentRow<5> audio;
        SentRow<5> peak;
        SentRow<2> midi;
        SentRow<1> control;
    };
    std::unordered_map<EdgeId, SentEdge> sentMeters;
    bool forceFullMeters = true;

    // Live values of modulated knobs on live nodes.
    void pushModulationUpdateEvent (const std::vector<ProjectController::ModulatedValueChange>& changes);

    // Lfo cycle positions.
    void pushLfoPhaseUpdateEvent (const std::vector<ProjectController::LfoPhaseChange>& changes);

    // Envelope cycle positions.
    void pushEnvelopePhaseUpdateEvent (const std::vector<ProjectController::EnvelopePhaseChange>& changes);

    // CurveLfo cycle positions.
    void pushCurveLfoPhaseUpdateEvent (const std::vector<ProjectController::CurveLfoPhaseChange>& changes);

    // NoiseModulator scope windows.
    void pushNoiseScopeUpdateEvent (const std::vector<ProjectController::NoiseScopeChange>& changes);

    // MidiSwitch active and pending inputs.
    void pushMidiSwitchUpdateEvent (const std::vector<ProjectController::MidiSwitchStateChange>& changes);

    // AudioSwitch active and pending inputs.
    void pushAudioSwitchUpdateEvent (const std::vector<ProjectController::AudioSwitchStateChange>& changes);

    // Sampler playback positions.
    void pushSamplerPlaybackEvent (const std::vector<ProjectController::SamplerPlaybackChange>& changes);

    // MIDI Clock LEDs. Full rate, so fast clocks blink.
    void pushMidiClockLedEvent (const std::vector<ProjectController::MidiClockLedChange>& changes);

    // MidiToControl output values.
    void pushMidiToControlEvent (const std::vector<MidiToControlChange>& changes);

    // Transpose and Velocity Note Ons since last tick.
    void pushMidiNoteActivityEvent (const std::vector<MidiNoteActivityChange>& changes);

    // Looper state, play head and length.
    void pushLooperEvent (const std::vector<LooperState>& states);

    // AudioLoop playheads.
    void pushAudioLoopPlaybackEvent (const std::vector<ProjectController::AudioLoopPlaybackChange>& changes);

    // Sequencer pattern anchors.
    void pushSequencerAnchorEvent (const std::vector<ProjectController::SequencerAnchorChange>& changes);

    // "drum-kit-update": per pad trigger count, velocity, position.
    // Every tick, no diffing.
    void pushDrumKitUpdateEvent (const std::vector<DrumKitPadChange>& changes);

    // Compressor gain reduction in dB.
    void pushCompressorGainReductionEvent (const std::vector<ProjectController::CompressorGainReductionChange>& changes);

    // Filter pre and post spectra.
    void pushFilterSpectrumEvent (const std::vector<ProjectController::FilterSpectrumChange>& changes);

    // Parametric EQ spectrum, half rate like the Filter's.
    void pushParametricEqSpectrumEvent (const std::vector<ProjectController::ParametricEqSpectrumChange>& changes);

    // Vocoder bands. Full rate: half rate visibly lags speech.
    void pushVocoderBandEvent (const std::vector<ProjectController::VocoderBandChange>& changes);

    // Arpeggiator held notes and step. Full rate.
    void pushArpeggiatorStateEvent (const std::vector<ProjectController::ArpeggiatorChange>& changes);

    // Chord out, slot and clock position. Full rate.
    void pushChordStateEvent (const std::vector<ProjectController::ChordChange>& changes);

    // Granular grains, plus ring peaks in Live mode.
    void pushGranularStateEvent (const std::vector<ProjectController::GranularChange>& changes);

    // Pitch Tracker reading and new hops.
    void pushPitchTrackerStateEvent (const std::vector<ProjectController::PitchTrackerChange>& changes);

    // Envelope Follower hops since the last tick.
    void pushEnvelopeFollowerEvent (const std::vector<EnvelopeFollowerChange>& changes);

    // Stereo Utility goniometer and correlation.
    void pushStereoUtilityEvent (const std::vector<StereoUtilityChange>& changes);

    // Meter node readings.
    void pushMeterNodeUpdateEvent (const std::vector<ProjectController::MeterNodeChange>& changes);

    // Saturation meters and curves.
    // Curves have their own event, so unchanged ones dedupe.
    void pushSaturationStateEvent (const std::vector<ProjectController::SaturationStateChange>& changes);
    void pushSaturationCurveEvent (const std::vector<ProjectController::SaturationCurveChange>& changes);

    // Recorder state, time and meter.
    void pushRecorderStateEvent (const std::vector<ProjectController::RecorderState>& states);

    // Hardware Input meter and channel presence.
    void pushHardwareInputStateEvent (const std::vector<ProjectController::HardwareInputState>& states);

    // Mixer recording and waiting-for-bar masks.
    void pushMixerRecordStateEvent (const std::vector<ProjectController::MixerRecordState>& states);

    // MidiRecorder state, time and event count.
    void pushMidiRecorderStateEvent (const std::vector<ProjectController::MidiRecorderState>& states);

    // Resampler capture, meter, sections and playback.
    void pushResamplerStateEvent (const std::vector<ProjectController::ResamplerLiveState>& states);

    JUCE_DECLARE_NON_COPYABLE (LiveStateBridge)
};

} // namespace loom
