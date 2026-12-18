#pragma once

#include "../Graph/GraphTypes.h"
#include "NodeDisplayTypes.h"   // not processor headers, see there

#include <array>
#include <optional>
#include <vector>

/*  The ~30Hz display snapshot, one vector per reading.
    Filled by pollState hooks, pushed by MainComponent. */

namespace loom
{

struct ParamChange { NodeId nodeId; uint32_t paramId; float value; };

// Live values of modulated params.
// Read from route cells, never writing params.
// which would risk a feedback loop.
struct ModulatedValueChange { NodeId nodeId; uint32_t paramId; float value; };

// LFO phase [0, 1), so retrigger shows.
struct LfoPhaseChange { NodeId nodeId; float phase; };

// Envelope phase [0, 1).
struct EnvelopePhaseChange { NodeId nodeId; float phase; };

// Curve LFO phase [0, 1).
struct CurveLfoPhaseChange { NodeId nodeId; float phase; };

// Noise scope window. gates are [start, end) pairs.
// pastOnly means it ends at the live position.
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

// Envelope Follower hops. Reading consumes them.
struct EnvelopeFollowerChange
{
    NodeId nodeId;
    EnvelopeFollowerDisplayState state;
};

// MIDI note markers. Reading consumes them.
struct MidiNoteActivityChange
{
    NodeId nodeId;
    MidiNoteActivityState state;
};

// Stereo Utility output analysis. Reading doesn't consume.
struct StereoUtilityChange
{
    NodeId nodeId;
    float correlation;
    float width;
    std::array<float, (size_t) kMeterGoniometerPointCount> gonioX;
    std::array<float, (size_t) kMeterGoniometerPointCount> gonioY;
};

// Compressor gain reduction, dB.
struct CompressorGainReductionChange { NodeId nodeId; float gainReductionDb; };

// Filter input and output spectra, [0, 1].
struct FilterSpectrumChange
{
    NodeId nodeId;
    std::array<float, (size_t) kFilterSpectrumBandCount> inputBands;
    std::array<float, (size_t) kFilterSpectrumBandCount> outputBands;
};

// Post-EQ spectrum, [0, 1].
struct ParametricEqSpectrumChange
{
    NodeId nodeId;
    std::array<float, (size_t) kParametricEqSpectrumBandCount> bands;
};

// Only the first bandCount envelopes are sent.
struct VocoderBandChange
{
    NodeId nodeId;
    int bandCount = 0;
    std::array<float, (size_t) kVocoderMaxBands> levels {};
};

// Arpeggiator held notes and last step.
struct ArpeggiatorChange
{
    NodeId nodeId;
    ArpeggiatorDisplayState state;
};

struct ChordChange
{
    NodeId nodeId;
    ChordDisplayState state;
};

// Grains and live ring peaks, newest first.
struct GranularChange
{
    NodeId nodeId;
    GranularDisplayState state;
    std::array<float, (size_t) kGranularLivePeakBuckets> livePeaks;
};

// Reading consumes hops: stay the only reader.
struct PitchTrackerChange
{
    NodeId nodeId;
    PitchTrackerDisplayState state;
};

// MeterNode readings.
// Optional arrays exist only while their view shows.
struct MeterNodeChange
{
    NodeId nodeId;
    float peakLeft;
    float peakRight;
    float rmsLeft;
    float rmsRight;
    float truePeakLeft;
    float truePeakRight;
    float truePeakMax;   // latched since reset.
    float levelLeft;     // L or Mid.
    float levelRight;    // R or Side.
    uint32_t clipCount;
    float lufsMomentary;
    float lufsShortTerm;
    float lufsIntegrated;
    float loudnessRange;
    float correlation;
    float width;
    std::optional<std::array<float, (size_t) kMeterSpectrumBandCount>> bands;
    // Side bands, Mid/Side mode only.
    std::optional<std::array<float, (size_t) kMeterSpectrumBandCount>> bandsSide;
    std::optional<std::vector<float>> scopeMin;   // length depends on ScopeQuality
    std::optional<std::vector<float>> scopeMax;
    std::optional<std::array<float, (size_t) kMeterGoniometerPointCount>> gonioX;
    std::optional<std::array<float, (size_t) kMeterGoniometerPointCount>> gonioY;
};

// Recorder state. Polling never starts or stops takes.
// Waveform peaks are pulled, not pushed.
// waitingForBar: Ctrl+click arm still pending.
struct RecorderState { NodeId nodeId; bool armed; bool recording; double elapsedSeconds; float peakLevel; float rmsLevel;
                        int waveformBucketCount; int waveformGeneration; bool waitingForBar; };

// connected is false without the chosen channels.
struct HardwareInputState { NodeId nodeId; float peakLevel; float rmsLevel; bool sourcePresent; };

// Bit N is input pair N+1.
struct MixerRecordState { NodeId nodeId; int recordingMask; int waitingForBarMask; int muteWaitingMask; };

// Event count and overflow show live progress.
struct MidiRecorderState { NodeId nodeId; bool armed; bool recording; double elapsedSeconds;
                            int capturedEventCount; bool overflowed; };

// Playback position, -1 while silent.
struct SamplerPlaybackChange { NodeId nodeId; float position; };

// isLedLit() consumes a flag: only reader.
struct MidiClockLedChange { NodeId nodeId; bool lit; };

// In Output order. Only Bend is bipolar.
struct MidiToControlChange { NodeId nodeId; std::array<float, 5> values; };

// `state` is LooperProcessor::State.
// lengthBeats 0 means Free. targetBeats 0 means Auto.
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

// Playhead, -1 while silent. Transport-independent,
// so it can't be derived client-side.
struct AudioLoopPlaybackChange { NodeId nodeId; float position; };

// 0 means no active or queued input.
// `live`: a manual pick overrides Sequence.
struct MidiSwitchStateChange { NodeId nodeId; PortId activeInput; PortId pendingInput; bool live = false; };

// As MidiSwitchStateChange.
struct AudioSwitchStateChange { NodeId nodeId; PortId activeInput; PortId pendingInput; bool live = false; };

// Pattern anchor, which triggers can move.
// Shared with DrumPattern. step is -1 when idle.
struct SequencerAnchorChange { NodeId nodeId; double anchorPpq; int step = -1; };

// Trigger counter, so two hits per tick both flash.
struct DrumKitPadChange
{
    NodeId nodeId;
    std::array<uint32_t, kDrumKitPadCount> triggerCounts {};
    std::array<float, kDrumKitPadCount> lastVelocities {};
    std::array<float, kDrumKitPadCount> playbackFractions {};
};

// playbackPosition -1 means silent.
// Waveform peaks are pulled separately.
struct ResamplerLiveState
{
    NodeId nodeId;
    bool armed;
    bool capturing;
    double elapsedBeats;
    // Latched Length limit in beats, 0 for Free.
    double limitBeats;
    float peakLevel;
    float rmsLevel;
    bool overran;
    int waveformBucketCount;
    int waveformGeneration;

    // Buckets per segment, 0 for Free.
    // Keeps the live waveform box a fixed width.
    int waveformBucketsPerSegment;

    int sectionCount;
    int selectedSection;
    float playbackPosition;
};

// Saturation peaks since last poll, Auto Gain, latency.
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

// Backend-computed shaper curve.
// Own event, so unchanged curves aren't resent.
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
    std::vector<ChordChange> chordChanges;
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
