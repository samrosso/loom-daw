#pragma once

#include "../Graph/GraphTypes.h"
#include "NodeDisplayTypes.h"   // not the processor headers: see its DESIGN NOTE

#include <array>
#include <optional>
#include <vector>

/*  The ~30Hz live display snapshot ProjectController::pollAllNodeState
    builds, one typed vector per kind of reading. Each kind's pollState hook
    (NodeKindTraits) appends its own entry; MainComponent turns each vector
    into its bridge push event. ProjectController re-exports every type here
    under its old nested name (ProjectController::LfoPhaseChange etc.). */

namespace loom
{

struct ParamChange { NodeId nodeId; uint32_t paramId; float value; };

// Modulation system: the "what is a modulated param's live value doing
// right now" push source. Reports every param with an active
// mappedControlPort, on any node kind (native or plugin), by reading
// ModulationRouter's per-route "last value delivered" cell
// (ModulationRoute::liveValue), not by reading the live processor/plugin
// parameter back and not by routing through setParam(), either of which
// would risk recreating the feedback loop syncPluginParams() guards
// against: this call is read-only and never mutates GraphModel's cached
// base value. Unconditional every tick, same "cheap, continuously
// changing, don't diff" precedent as pollEdgeMeters(). Called from the
// same ~30Hz timer as the others.
struct ModulatedValueChange { NodeId nodeId; uint32_t paramId; float value; };

// LFO waveform visualizer (ui/src/nodes/LfoNode.tsx): every live
// NodeKind::Lfo node's current cycle position, [0, 1). Read straight off
// LfoProcessor::getCurrentPhase() (a plain atomic, not one of
// ModulationRouter's stable cells) rather than derived client-side from
// rate/sync params, so the frontend's playhead stays correct through
// MIDI retrigger without needing to know that happened. Same
// "unconditional every tick, no diffing" contract as pollEdgeMeters():
// phase is always moving (or was just reset) either way. Called from the
// same ~30Hz timer as the others.
struct LfoPhaseChange { NodeId nodeId; float phase; };

// ADSR envelope visualizer (ui/src/nodes/EnvelopeNode.tsx): every live
// NodeKind::Envelope node's current cycle position, [0, 1). Same
// contract as LfoPhaseChange, reading EnvelopeProcessor::
// getCurrentPhase().
struct EnvelopePhaseChange { NodeId nodeId; float phase; };

// Curve LFO visualizer (ui/src/nodes/CurveLfoNode.tsx): every live
// NodeKind::CurveLfo node's current cycle position, [0, 1). Same
// contract as LfoPhaseChange, reading CurveLfoProcessor::
// getCurrentPhase().
struct CurveLfoPhaseChange { NodeId nodeId; float phase; };

// Noise scope (ui/src/nodes/NoiseNode.tsx): every live NodeKind::NoiseModulator
// node's scrolling window, from NoiseModulatorProcessor::computeScope.
// values[j] (Mod Out) and valuesB[j] (Out B) sit at cycle position
// (first + j) / samplesPerCycle; position is the live cycle index plus
// phase. gates holds [start, end) position pairs, loopStarts each loop
// pass start; pastOnly means the window ends at the live position (Sample
// In patched). Unconditional every tick; a stopped node repeats an
// identical payload, which PushEventBatch drops.
struct NoiseScopeChange
{
    NodeId nodeId = 0;
    double position = 0.0;
    int64_t first = 0;
    int samplesPerCycle = 24;
    bool pastOnly = false;
    std::vector<float> values;
    std::vector<float> valuesB;
    std::vector<double> gates;
    std::vector<double> loopStarts;
};

// Envelope Follower level history (ui/src/nodes/EnvelopeFollowerNode.tsx):
// every live NodeKind::EnvelopeFollower node's display hops since the last
// poll, from EnvelopeFollowerProcessor::readDisplayState (its "display
// history" DESIGN NOTE). Reading consumes the hops, like PitchTrackerChange.
struct EnvelopeFollowerChange
{
    NodeId nodeId;
    EnvelopeFollowerDisplayState state;
};

// MIDI Transpose / MIDI Velocity live note markers (ui/src/nodes/
// MidiTransposeNode.tsx, MidiVelocityNode.tsx): the Note Ons each live node
// of either kind passed since the last poll, from MidiNoteActivityRing.
// Reading consumes them, like EnvelopeFollowerChange.
struct MidiNoteActivityChange
{
    NodeId nodeId;
    MidiNoteActivityState state;
};

// Stereo Utility goniometer and correlation (ui/src/nodes/
// StereoUtilityNode.tsx): every live NodeKind::StereoUtility node's output
// StereoAnalyzer readings, the same three products MeterNodeChange carries
// for its Correlation and Gonio views. Not consumed by reading.
struct StereoUtilityChange
{
    NodeId nodeId;
    float correlation;
    float width;
    std::array<float, (size_t) kMeterGoniometerPointCount> gonioX;
    std::array<float, (size_t) kMeterGoniometerPointCount> gonioY;
};

// Compressor gain-reduction meter (ui/src/nodes/CompressorNode.tsx):
// every live NodeKind::Compressor node's current gain reduction in dB,
// read straight off CompressorProcessor::getCurrentGainReductionDb().
// Same "unconditional every tick, no diffing, read a plain atomic"
// contract as LfoPhaseChange.
struct CompressorGainReductionChange { NodeId nodeId; float gainReductionDb; };

// Filter spectrum-analyzer overlay (ui/src/nodes/FilterNode.tsx): every
// live NodeKind::Filter node's low-res spectra at two points, the raw
// input reaching the node and the post-filter output, each
// FilterProcessor::spectrumBandCount log-spaced bands already normalised
// to [0, 1] (0 = -100 dBFS floor .. 1 = 0 dBFS) with the analyzer's
// fall-off ballistics applied audio-thread-side (FilterProcessor::
// copyInput/OutputSpectrumBands). Same "unconditional every tick, no
// diffing, read plain atomics" contract as LfoPhaseChange, just two
// fixed-size arrays per node instead of a scalar.
struct FilterSpectrumChange
{
    NodeId nodeId;
    std::array<float, (size_t) kFilterSpectrumBandCount> inputBands;
    std::array<float, (size_t) kFilterSpectrumBandCount> outputBands;
};

// Parametric EQ analyzer (ui/src/nodes/ParametricEqNode.tsx): every live
// NodeKind::ParametricEq node's post-EQ spectrum, ParametricEqProcessor::
// spectrumBandCount bands normalised to [0, 1]. Same "unconditional every
// tick, read plain atomics" contract as FilterSpectrumChange.
struct ParametricEqSpectrumChange
{
    NodeId nodeId;
    std::array<float, (size_t) kParametricEqSpectrumBandCount> bands;
};

// Vocoder band display (ui/src/nodes/VocoderNode.tsx): every live
// NodeKind::Vocoder node's band count and each band's modulator envelope,
// [0, 1] over VocoderProcessor::displayFloorDb..0 dBFS. Only the first
// bandCount entries are sent. Same "unconditional every tick, read plain
// atomics" contract as ParametricEqSpectrumChange.
struct VocoderBandChange
{
    NodeId nodeId;
    int bandCount = 0;
    std::array<float, (size_t) kVocoderMaxBands> levels {};
};

// Arpeggiator step display (ui/src/nodes/ArpeggiatorNode.tsx): every live
// NodeKind::Arpeggiator node's held notes and the step it last fired.
// Read off plain atomics every tick, same contract as the spectra above.
struct ArpeggiatorChange
{
    NodeId nodeId;
    ArpeggiatorDisplayState state;
};

// Granular grain display (ui/src/nodes/GranularNode.tsx): every live
// NodeKind::Granular node's sounding grains, plus its live ring's peak
// history, newest first. Plain atomics, same contract as the above.
struct GranularChange
{
    NodeId nodeId;
    GranularDisplayState state;
    std::array<float, (size_t) kGranularLivePeakBuckets> livePeaks;
};

// Pitch Tracker display (ui/src/nodes/PitchTrackerNode.tsx): every live
// NodeKind::PitchTracker node's current reading plus the analysis hops
// since the previous poll, oldest first. Reading consumes those hops, so
// pollAllNodeState must stay the only reader.
struct PitchTrackerChange
{
    NodeId nodeId;
    PitchTrackerDisplayState state;
};

// Meter node tab-strip data (ui/src/nodes/MeterNode.tsx): every live
// NodeKind::Meter node's own MeterProcessor readings. peak/RMS/
// true-peak/clip-count (Level view) read straight off its plain atomics,
// same "unconditional every tick, no diffing" contract as
// FilterSpectrumChange. Unlike Output (which reads the edge tap, see
// EdgeMeterLevel), a Meter node's Level view is sourced from its own
// dedicated processor as of the design's Phase 2, see MeterProcessor.h.
//
// `bands` (Phase 3, "Spectrum family") is populated only while the
// node's View param resolves to Spectrum or Spectrogram. Both views
// share this one array (MeterProcessor's SpectrumAnalyzer has one
// measurement point, gated the same way), so at most one array ships
// per node per tick. std::nullopt the rest of the time, deliberately not
// stale/zeroed data, so the frontend can tell "no bands this tick" apart
// from "every band is silent."
//
// Phase 4 ("Remaining views") fills in the rest of the wire format:
// lufsMomentary/lufsShortTerm/lufsIntegrated/loudnessRange/correlation/
// width are always present (their backing units run unconditionally
// regardless of `activeView`, same as peakLeft/rmsLeft above).
// scopeMin/scopeMax/gonioX/gonioY follow the same "present only while
// its own view is active" optional contract as `bands`, one array set
// per node per tick at most (Scope XOR Gonio, same as Spectrum/
// Spectrogram XOR sharing `bands`).
//
// scopeMin/scopeMax are vectors, not fixed arrays like bands/gonioX/
// gonioY, because Meter node polish round 2's ScopeQuality param makes
// their length variable at runtime (kMeterScopeFrameCount/128 or
// kMeterScopeFrameCountMax/512, MeterProcessor::getScopeFrameCount()).
// Built on the message thread from this same ~30Hz timer, like every
// other snapshot vector on ProjectController::Snapshot, so the
// allocation is not audio-thread-reachable.
struct MeterNodeChange
{
    NodeId nodeId;
    float peakLeft;
    float peakRight;
    float rmsLeft;
    float rmsRight;
    float truePeakLeft;
    float truePeakRight;
    float truePeakMax;   // linear, latched since the last loudness reset
    float levelLeft;     // the gauge level after Ballistics (L or Mid)
    float levelRight;    // (R or Side)
    uint32_t clipCount;
    float lufsMomentary;
    float lufsShortTerm;
    float lufsIntegrated;
    float loudnessRange;
    float correlation;
    float width;
    std::optional<std::array<float, (size_t) kMeterSpectrumBandCount>> bands;
    // Side's bands, beside `bands` (then Mid) in Mid/Side mode only.
    std::optional<std::array<float, (size_t) kMeterSpectrumBandCount>> bandsSide;
    std::optional<std::vector<float>> scopeMin;   // length is ScopeQuality-dependent - see this struct's own comment
    std::optional<std::vector<float>> scopeMax;
    std::optional<std::array<float, (size_t) kMeterGoniometerPointCount>> gonioX;
    std::optional<std::array<float, (size_t) kMeterGoniometerPointCount>> gonioY;
};

// Recorder readout (ui/src/nodes/RecorderNode.tsx): every live
// NodeKind::Recorder node's armed/recording state, elapsed record time,
// and Peak/RMS meter, read straight off RecorderProcessor's plain
// atomics (isArmed/isRecording/getElapsedRecordSeconds/getPeakLevel/
// getRmsLevel). Same "unconditional every tick, no diffing, read a
// plain atomic" contract as LfoPhaseChange/SamplerPlaybackChange.
// Doesn't drive any record start/stop side effect: see
// RecorderProcessor.h's DESIGN NOTE for why those live only in
// play()/stop()/setParam() below, never in a passive poll.
// waveformBucketCount/waveformGeneration are cheap scalars only; the
// bulk peak data rides getRecorderWaveform() below, a pull, not this
// 30Hz push.
// waitingForBar: armed with Ctrl+click and still waiting for the bar
// line its take starts on (armRecordAtNextBar()).
struct RecorderState { NodeId nodeId; bool armed; bool recording; double elapsedSeconds; float peakLevel; float rmsLevel;
                        int waveformBucketCount; int waveformGeneration; bool waitingForBar; };

// Hardware Input meter (ui/src/nodes/HardwareInputNode.tsx): post-gain
// Peak/RMS, and whether the last pass found its chosen channels on the
// device (false: no input device, or a channel the device lacks).
struct HardwareInputState { NodeId nodeId; float peakLevel; float rmsLevel; bool sourcePresent; };

// Mixer record buttons (ui/src/nodes/MixerNode.tsx): which channels of
// a live Mixer are actually recording, and which are waiting for a bar
// line (armRecordAtNextBar()). Bit N is input pair N+1. Same
// "unconditional every tick, read a plain atomic" shape as RecorderState.
// muteWaitingMask: channels whose Ctrl+clicked Mute waits for the bar
// line (setMuteAtNextBar()). Rides here so Mute needs no second event.
struct MixerRecordState { NodeId nodeId; int recordingMask; int waitingForBarMask; int muteWaitingMask; };

// MidiRecorder live state (MidiRecorderNode.tsx): same "unconditional
// every tick, no diffing, read a plain atomic" shape as RecorderState.
// No peak/RMS (this taps MIDI, not audio); capturedEventCount/overflowed
// are this node's live-progress readout instead, matching
// RecorderProcessor's waveformBucketCount/waveformGeneration precedent
// of a cheap scalar the frontend polls at 30Hz.
struct MidiRecorderState { NodeId nodeId; bool armed; bool recording; double elapsedSeconds;
                            int capturedEventCount; bool overflowed; };

// Sampler waveform visualizer (ui/src/nodes/SamplerNode.tsx): every live
// NodeKind::Sampler node's current playback position, read straight off
// SamplerProcessor::getCurrentPlaybackFraction(). Same "unconditional
// every tick, no diffing, read a plain atomic" contract as
// LfoPhaseChange. -1 for a node with nothing currently sounding; the
// frontend hides its playhead rather than treating that as a real
// position.
struct SamplerPlaybackChange { NodeId nodeId; float position; };

// MIDI Clock pulse LED (ui/src/nodes/MidiClockNode.tsx): every live
// NodeKind::MidiClock node's LED, from MidiClockProcessor::isLedLit().
// That read consumes a pulse flag, so this poll must stay its only caller.
struct MidiClockLedChange { NodeId nodeId; bool lit; };

// MIDI to Control value bars (ui/src/nodes/MidiToControlNode.tsx): every
// live NodeKind::MidiToControl node's five outputs at the end of the last
// block, in MidiToControlProcessor::Output order (Pitch, Velocity, CC,
// Aftertouch, Bend). Bend is bipolar, the rest unipolar.
struct MidiToControlChange { NodeId nodeId; std::array<float, 5> values; };

// Looper node (ui/src/nodes/LooperNode.tsx): every live NodeKind::Looper
// node's transport state, read off LooperProcessor's published atomics.
// `state` is LooperProcessor::State as an int. `lengthBeats` is 0 for a
// Free loop. While recording, `lengthSeconds` is the take so far,
// `targetBeats` the fixed Sync length (0 for Auto) and `position` its progress.
struct LooperState
{
    NodeId nodeId;
    int state;
    float position;
    float lengthSeconds;
    float lengthBeats;
    bool canUndo;
    bool canRedo;
    bool synced;
    bool stopPending;
    float targetBeats;
};

// AudioLoop compact-node playhead (ui/src/nodes/AudioLoopNode.tsx): every
// live NodeKind::AudioLoop node's current local-beat position, read
// straight off AudioLoopProcessor::getCurrentPlaybackFraction(). Same
// "unconditional every tick, no diffing, read a plain atomic" contract
// as SamplerPlaybackChange, and for the same reason: unlike PianoRoll,
// this can't be derived client-side from ppqPosition alone, since
// Trigger/Hold/One-Shot are transport-independent by design (see
// AudioLoopProcessor.h). -1 for a node with nothing currently audible.
struct AudioLoopPlaybackChange { NodeId nodeId; float position; };

// MidiSwitch active/pending-input highlight (ui/src/nodes/
// MidiSwitchNode.tsx): every live NodeKind::MidiSwitch node's
// currently-resolved active input and any manual switch still queued but
// not yet landed, read straight off MidiSwitchOutputProcessor's plain
// atomics (getActiveInput/getPendingInput). Same "unconditional every
// tick, no diffing, read a plain atomic" contract as LfoPhaseChange. 0
// (invalidPortId) for "nothing active yet"/"nothing queued" respectively.
// `live`: Sequence mode is no longer following its sequence (a manual pick).
struct MidiSwitchStateChange { NodeId nodeId; PortId activeInput; PortId pendingInput; bool live = false; };

// AudioSwitch active/pending-input highlight (ui/src/nodes/
// AudioSwitchNode.tsx): MidiSwitchStateChange's exact analogue, reading
// AudioSwitchProcessor's plain atomics instead.
struct AudioSwitchStateChange { NodeId nodeId; PortId activeInput; PortId pendingInput; bool live = false; };

// Sequencer step playhead (ui/src/nodes/SequencerNode.tsx): every live
// NodeKind::Sequencer node's live pattern anchor
// (SequencerProcessor::getLiveAnchorPpq()). Same "unconditional every
// tick, no diffing, read a plain atomic" contract as LfoPhaseChange.
// Unlike PianoRollNode.tsx's playhead (derived client-side from
// ppqPosition alone), a Sequencer's on-screen step can't be derived that
// way once a Trigger or the One-Shot transport-start re-arm has moved
// the anchor away from 0, same transport-independent reasoning as
// AudioLoopPlaybackChange.
//
// Also carries every NodeKind::DrumPattern node's anchor
// (DrumPatternProcessor::getLiveAnchorPpq()): both kinds share one
// "sequencer-anchor-update" event and one liveStore key, keyed by node id,
// rather than a twin vector per kind.
// `step` is the Sequencer's current step after Direction
// (SequencerProcessor::getLiveStep), -1 when idle or for a Drum Pattern.
struct SequencerAnchorChange { NodeId nodeId; double anchorPpq; int step = -1; };

// NodeKind::DrumKit: per pad, a trigger counter (rises once per note-on,
// so the UI flashes two hits landing in one tick), the last hit's velocity
// 0..1, and the newest sounding voice's playback fraction or -1. Relaxed
// atomics on the processor, the getCurrentPlaybackFraction contract.
struct DrumKitPadChange
{
    NodeId nodeId;
    std::array<uint32_t, kDrumKitPadCount> triggerCounts {};
    std::array<float, kDrumKitPadCount> lastVelocities {};
    std::array<float, kDrumKitPadCount> playbackFractions {};
};

// Resampler node design (ui/src/nodes/ResamplerNode.tsx): every live
// NodeKind::Resampler node's armed/capturing state, elapsed capture
// beats, Peak/RMS meter, overrun flag, live waveform's cheap scalars,
// and current section count/selection. Same "unconditional every tick,
// no diffing, read a plain atomic" shape as RecorderState, generalized
// with the section navigation fields Recorder has no equivalent of.
// playbackPosition mirrors SamplerPlaybackChange's "-1 means nothing
// sounding" contract. The bulk waveform peak data rides
// getResamplerWaveform() below, a pull, not this push, same split as
// RecorderState/getRecorderWaveform().
struct ResamplerLiveState
{
    NodeId nodeId;
    bool armed;
    bool capturing;
    double elapsedBeats;
    // The in-flight capture's own latched Length limit in beats, or 0
    // for "Free" — see ResamplerCaptureProcessor::getCaptureLimitBeats.
    // Pushed alongside elapsedBeats so the node can draw a real
    // progress bar for a fixed-length capture instead of an
    // open-ended count.
    double limitBeats;
    float peakLevel;
    float rmsLevel;
    bool overran;
    int waveformBucketCount;
    int waveformGeneration;

    // How many buckets one whole segment is worth, or 0 for Length =
    // Free (which has no fixed segment to normalise against and simply
    // grows). This is what lets the node draw its live capture across a
    // FIXED, segment-length-wide waveform box - the buckets so far
    // occupy count/bucketsPerSegment of it - rather than stretching
    // whatever has arrived so far to full width, which would make the
    // drawing shrink backwards as the segment filled.
    int waveformBucketsPerSegment;

    int sectionCount;
    int selectedSection;
    float playbackPosition;
};

// Saturation meters (ui/src/nodes/SaturationNode.tsx): every live
// NodeKind::Saturation node's input/output/shaper peaks since the last poll
// (SaturationProcessor::takeLiveReadout, linear), its Auto Gain correction
// in dB and its reported latency in samples. Unconditional every tick, same
// contract as CompressorGainReductionChange.
struct SaturationStateChange
{
    NodeId nodeId;
    float inputPeak;
    float outputPeak;
    float shaperPeak;
    float autoGainDb;
    int latencySamples;
    float latencyMs;   // latencySamples at the processor's own rate
};

// Saturation transfer display: the static shaper curve the backend
// computes (SaturationProcessor::computeTransferCurve), so the frontend never
// re-implements the shaper math. Built every tick, but it rides its own push
// event, so PushEventBatch's identical-payload skip only sends it when a
// curve actually changed.
struct SaturationCurveChange
{
    NodeId nodeId;
    SaturationTransferCurve curve;
};

struct AllNodeStateSnapshot
{
    std::vector<ParamChange> pluginParamChanges;
    std::vector<LfoPhaseChange> lfoPhaseChanges;
    std::vector<EnvelopePhaseChange> envelopePhaseChanges;
    std::vector<CurveLfoPhaseChange> curveLfoPhaseChanges;
    std::vector<NoiseScopeChange> noiseScopeChanges;
    std::vector<CompressorGainReductionChange> compressorGainReductionChanges;
    std::vector<FilterSpectrumChange> filterSpectrumChanges;
    std::vector<ParametricEqSpectrumChange> parametricEqSpectrumChanges;
    std::vector<VocoderBandChange> vocoderBandChanges;
    std::vector<ArpeggiatorChange> arpeggiatorChanges;
    std::vector<GranularChange> granularChanges;
    std::vector<PitchTrackerChange> pitchTrackerChanges;
    std::vector<EnvelopeFollowerChange> envelopeFollowerChanges;
    std::vector<MidiNoteActivityChange> midiNoteActivityChanges;
    std::vector<StereoUtilityChange> stereoUtilityChanges;
    std::vector<RecorderState> recorderStates;
    std::vector<HardwareInputState> hardwareInputStates;
    std::vector<MixerRecordState> mixerRecordStates;
    std::vector<MidiRecorderState> midiRecorderStates;
    std::vector<SamplerPlaybackChange> samplerPlaybackChanges;
    std::vector<MidiClockLedChange> midiClockLeds;
    std::vector<MidiToControlChange> midiToControlChanges;
    std::vector<LooperState> looperStates;
    std::vector<AudioLoopPlaybackChange> audioLoopPlaybackChanges;
    std::vector<MidiSwitchStateChange> midiSwitchStateChanges;
    std::vector<AudioSwitchStateChange> audioSwitchStateChanges;
    std::vector<ModulatedValueChange> modulatedValueChanges;
    std::vector<SequencerAnchorChange> sequencerAnchorChanges;
    std::vector<DrumKitPadChange> drumKitChanges;
    std::vector<ResamplerLiveState> resamplerStates;
    std::vector<MeterNodeChange> meterNodeChanges;
    std::vector<SaturationStateChange> saturationStates;
    std::vector<SaturationCurveChange> saturationCurves;
};

} // namespace loom
