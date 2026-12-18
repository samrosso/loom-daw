#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace loom
{

using NodeId = uint64_t;
using EdgeId = uint64_t;
using PortId = uint32_t;

// "No node/edge". Failed operations return it, not throw.
inline constexpr NodeId invalidNodeId = 0;
inline constexpr EdgeId invalidEdgeId = 0;

enum class PortKind { Audio, Midi, Control };   // Control = block-rate modulation/automation
enum class PortDirection { In, Out };

// Quality param id of Control sources. Low or High.
// High forces per-sample ramps and skips smoothing.
// Macro is flat, so it has none.
// Chosen high to avoid colliding with DSP ids.
inline constexpr uint32_t kControlSourceQualityParamId = 500;

// Level view param ids, shared by Meter and Output.
// Read by meterShared.tsx. High to avoid collisions.
inline constexpr uint32_t kMeterScaleParamId = 600;
inline constexpr uint32_t kMeterBallisticsParamId = 601;
inline constexpr uint32_t kMeterTargetParamId = 602;

// Selected view tab, Meter only.
// MeterProcessor reads it to pick the analysis.
inline constexpr uint32_t kMeterViewParamId = 603;

// Spectrum Slope and Hold, Meter only, frontend only.
// Slope: 0/3/4.5/6 dB/oct. Hold: Off/On.
inline constexpr uint32_t kMeterSpectrumSlopeParamId = 604;
inline constexpr uint32_t kMeterSpectrumHoldParamId = 605;

// Meter view params. ScopeWindow is ms, sent to ScopeCapture.
// The rest below are mostly frontend-only.
inline constexpr uint32_t kMeterScopeWindowParamId = 606;
// LoudnessTarget: -14/-16/-23/-24 LUFS display line only.
inline constexpr uint32_t kMeterLoudnessTargetParamId = 607;

// Scope Sync/Division/Mod, like DelayProcessor's trio.
// The processor resolves the window from playhead BPM.
// ScopeWindow applies only while Sync is Off.
inline constexpr uint32_t kMeterScopeSyncParamId = 608;
inline constexpr uint32_t kMeterScopeDivisionParamId = 609;
inline constexpr uint32_t kMeterScopeModParamId = 610;
// ScopeQuality: Low 128 pairs, High 512. Backend.
inline constexpr uint32_t kMeterScopeQualityParamId = 611;
// SpectrumQuality: 2048 or 8192-point FFT, backend.
// High resolves lows better but settles ~185 ms later.
inline constexpr uint32_t kMeterSpectrumQualityParamId = 612;
// SpectrumShape: Curve/Bars/Sono, frontend only.
inline constexpr uint32_t kMeterSpectrumShapeParamId = 613;

// ResetOnPlay: resets loudness, LRA and true-peak max.
// Only on stop-to-play, not loops or seeks.
inline constexpr uint32_t kMeterResetOnPlayParamId = 614;

// ChannelMode: Mid/Side meters M and S.
// Clips and true peak stay on L/R.
inline constexpr uint32_t kMeterChannelModeParamId = 615;
// SpectrumSpeed: 0.35 / 1 / 3 s per 60 dB.
inline constexpr uint32_t kMeterSpectrumSpeedParamId = 616;
// SpectrumRange: 60/80/100 dB floor, display only.
inline constexpr uint32_t kMeterSpectrumRangeParamId = 617;

// Highest Meter id; all from kMeterScaleParamId are view state.
// Bump it when appending a Meter param.
inline constexpr uint32_t kMeterLastParamId = kMeterSpectrumRangeParamId;

// Spectrum band count, shared by every shape.
inline constexpr int kMeterSpectrumBandCount = 96;

// Fixed point counts for Scope and Goniometer views.
inline constexpr int kMeterScopeFrameCount = 128;
// Scope High frame count. ScopeCapture always allocates this.
inline constexpr int kMeterScopeFrameCountMax = 512;
inline constexpr int kMeterGoniometerPointCount = 192;

// dBFS gauge span. Hand-synced with meterShared.tsx.
// +3 matches MixerProcessor::maxLevelDb.
inline constexpr float kMeterFloorDb = -60.0f;
inline constexpr float kMeterCeilingDb = 3.0f;

struct PortDescriptor
{
    PortId id = 0;
    juce::String name;
    PortKind kind = PortKind::Audio;
    PortDirection direction = PortDirection::In;
    int channels = 2;   // meaningful for PortKind::Audio only.

    // Audio In only: sum wider sources instead of truncating.
    // Not inferred from channels: mono plugin ports truncate.
    // Only portSumsWiderSources() decides this.
    bool sumsWiderSources = false;

    // Control Out only: native range of the source.
    // Derived from NodeKind by controlSourceRange(), never saved.
    // Every source is [-1, 1] today.
    // Kept so differing ranges normalize correctly.
    float controlRangeMin = -1.0f;
    float controlRangeMax = 1.0f;
};

// A plugin input bus beyond the main one.
// Disabled buses have no port; the UI offers toggles.
struct PluginBusDescriptor
{
    int busIndex = 0;          // input bus index, never 0.
    juce::String name;         // the bus's declared name, e.g. "Sidechain".
    int defaultChannels = 2;
    bool enabled = false;
};

struct ParamDescriptor
{
    uint32_t id = 0;                          // the plugin's native param id.
    juce::String name;
    float defaultValue = 0.0f;
    juce::Range<float> range { 0.0f, 1.0f };
    bool exposed = false;                     // shown as a knob on the node.
    std::optional<PortId> mappedControlPort;  // set => an incoming Control edge.
                                               // modulates around defaultValue
                                               // via ModulationRouter. The knob
                                               // stays draggable as base.
    bool stepped = false;                     // a discrete choice, e.g. Filter's.
                                               // Mode). setControlTarget refuses
                                               // these: modulating discrete
                                               // choices is DSP-unstable.

    // Stepped, yet cables may drive it. The node rounds.
    // Derived by traits, saved only for Group mirrors.
    bool quantized = false;

    // Logarithmic taper, e.g. frequency or sustain.
    // Derived from name and range, never saved.
    // Never set for plugin params: they may already curve.
    // ModulationRouter and Knob.tsx both read it.
    bool logarithmic = false;

    // Stepped choice names, see ParamOptionLabels.h.
    // Derived like logarithmic, never saved.
    juce::StringArray optionLabels;

    // Double-click reset value, fixed at creation.
    // defaultValue is actually the live current value.
    float resetValue = 0.0f;

    // Set on a member param exposed to its Group.
    // Unrelated to `exposed`.
    bool exposedToGroup = false;

    // Group mirrors only: the real node/param written.
    // Both set or both empty.
    std::optional<NodeId> groupExposedFromNode;
    std::optional<uint32_t> groupExposedFromParam;
};

// Decides ParamDescriptor::logarithmic from name and range.
// Gain params are dB already, so excluded.
// Never applied to bipolar ranges.
// Shared so create and load paths can't drift.
// Envelope Sustain is excluded: a toggle decides it.
inline bool isLogarithmicParamName (const juce::String& name, float rangeStart)
{
    if (rangeStart < 0.0f)
        return false;

    // "q" sweeps logarithmically like a frequency.
    for (const auto* keyword : { "sustain", "freq", "frequency", "cutoff", "hz", "q" })
        if (name.containsWholeWordIgnoreCase (keyword))
            return true;

    return false;
}

enum class NodeKind
{
    // Retired slots keep later kinds' saved ints.
    // Nothing ever created them, so no migration.
    RetiredTrack, Gain, Pan, Mixer, RetiredSend, RetiredReturn, Lfo,

    // MIDI-gated ADSR control source, see EnvelopeProcessor.h.
    // Mod Out is unipolar [0, 1], unlike other sources.
    Envelope,

    // LFO with a user-drawn curve, see CurveLfoProcessor.h.
    CurveLfo,

    FeedbackDelay,       // one node, two live halves.
    PluginInstance,
    Input, Output,
    PianoRoll,           // looping MIDI pattern, see PianoRollProcessor.h.
    Sequencer,           // step gates fixed at C3, see SequencerProcessor.h.
    Sampler,             // MIDI instrument, see SamplerProcessor.h.
    Oscillator,          // polyphonic synth tone, see OscillatorProcessor.h.
    Filter,              // multi-mode resonant filter, see FilterProcessor.h.
    Compressor,          // see CompressorProcessor.h.
    // Retired tanh Saturation; slot keeps saved ints.
    // Load migrates it, see migrateRetiredSaturationNodes.
    RetiredSaturation,
    Chorus,              // see ChorusProcessor.h.
    Reverb,              // see ReverbProcessor.h.
    StereoUtility,       // see StereoUtilityProcessor.h.

    // dB meter with five views, see MeterProcessor.h.
    // Audio passes bit for bit.
    Meter,

    // Group is metadata only; ports mirror its children.
    // GroupInput/GroupOutput are live passthroughs, one each.
    // wireLiveConnection redirects Group edges to them.
    Group, GroupInput, GroupOutput,

    // MIDI switcher, switching on grid boundaries.
    // Several live nodes, since each has one MIDI pin.
    MidiSwitch,

    // Noise and sample-and-hold source, like Lfo.
    NoiseModulator,

    // Transposes MIDI by semitones.
    MidiTranspose,

    // Snaps MIDI pitches to a scale.
    ScaleFit,

    // 1..16 renamable knobs, each with a Control Out.
    // No inputs. See MacroProcessor.h.
    Macro,

    // Stereo delay with internal feedback, see DelayProcessor.h.
    // Unlike FeedbackDelay, needs no graph cycle.
    Delay,

    // 3-band crossover with per-band outputs and gains.
    // See BandSplitterProcessor.h.
    BandSplitter,

    // Passthrough capturing to WAV, following transport.
    // Disk writes happen off the audio thread.
    // See RecorderProcessor.h.
    Recorder,

    // Multitrack clip arranger with per-track outputs.
    // Buses added and removed live; identity is order.
    // Loop Mode and Trigger Mode are independent params.
    // See AudioLoopProcessor.h.
    AudioLoop,

    // MidiSwitch's model, crossfading audio inputs.
    // One processor: audio ports need no extra nodes.
    // See AudioSwitchProcessor.h.
    AudioSwitch,

    // MIDI passthrough capturing takes into a pattern.
    // Never plays the pattern back.
    // Shares Recorder's arm and transport lifecycle.
    // Capture flows audio thread to message thread.
    // Take history is session-only.
    MidiRecorder,

    // 1..16 momentary buttons, each Control and MIDI Out.
    // Presses bypass params and undo.
    // One live node per button, no shared state.
    // Kinds persist as ints: only append, never insert.
    ButtonMacro,

    // Stereo in to two mono outs. Appended, never insert.
    StereoSplitter,

    // Two mono ins to stereo.
    StereoMerger,

    // Hardware MIDI source with its own MidiInput.
    // Independent of Settings > MIDI.
    PianoInput,

    // Equal-power crossfade of two inputs, Balance [-1, 1].
    Fade,

    // Canvas text box. No ports, params or processor.
    // Content lives in the NodeDescriptor note fields.
    Note,

    // Feedback-safe capture and one-shot playback.
    // Two live nodes, see addLiveResamplerNode.
    Resampler,

    // 8-band parametric EQ, see ParametricEqProcessor.h.
    ParametricEq,

    // Arpeggiator, free-running while stopped.
    // See ArpeggiatorProcessor.h.
    Arpeggiator,

    // Control math over 2..8 inputs, see MathProcessor.h.
    Math,

    // Granular synth, holds a samplePath like Sampler.
    // See GranularProcessor.h.
    Granular,

    // Lookahead limiter; Lookahead sets latency. LimiterProcessor.h.
    Limiter,

    // Gate/expander with Sidechain, see GateProcessor.h.
    Gate,

    // Monophonic YIN tracker to MIDI, see PitchTrackerProcessor.h.
    PitchTracker,

    // Tunnel: cable-free link by channel name.
    // One kind per channel, kept by setTunnelKind.
    // Audio/MIDI links are hidden connections, zero latency.
    // Control links are resolved by republishModulationRoutes.
    TunnelIn,
    TunnelOut,

    // Multi-mode saturation, see SaturationProcessor.h.
    Saturation,

    // Reshapes Note On velocity, see MidiVelocityProcessor.h.
    MidiVelocity,

    // Internal clock pulses as MIDI, see MidiClockProcessor.h.
    MidiClock,

    // Audio level to unipolar Control, see EnvelopeFollowerProcessor.h.
    EnvelopeFollower,

    // Hardware audio input, see HardwareInputProcessor.h DESIGN NOTE.
    HardwareInput,

    // See PhaserProcessor.h and FlangerProcessor.h.
    Phaser,
    Flanger,

    // 16-pad drum sampler, see DrumKitProcessor.h.
    DrumKit,

    // 16-lane step pattern, see DrumPatternProcessor.h.
    DrumPattern,

    // Hardware MIDI destination, see MidiOutputProcessor.h.
    MidiOutput,

    // Splits MIDI across outputs, see MidiSplitterProcessor.h.
    MidiSplitter,

    // MIDI to five Control Outs, see MidiToControlProcessor.h.
    MidiToControl,

    // Stereo looper, loop not saved. See LooperProcessor.h.
    Looper,

    // Channel vocoder, see VocoderProcessor.h.
    Vocoder,

    // Pitch shifter, see PitchShifterProcessor.h.
    PitchShifter,

    // UI "Mod Clips": AudioSwitch engine on Control signals.
    // See nodeKindUsesAudioSwitchEngine.
    ModSwitch,

    // One synthesized drum per node, see DrumSynthProcessor.h.
    DrumSynth,

    // Notes to chords and progressions, see ChordProcessor.h.
    Chord
};

// Keep at the last entry. Sizes the node-kind registry.
inline constexpr int nodeKindCount = static_cast<int> (NodeKind::Chord) + 1;

// Meter/Output display params: saved, never undo steps.
[[nodiscard]] inline constexpr bool isViewStateParam (NodeKind kind, uint32_t paramId) noexcept
{
    return (kind == NodeKind::Meter || kind == NodeKind::Output)
        && paramId >= kMeterScaleParamId && paramId <= kMeterLastParamId;
}

// DESIGN NOTE: ModSwitch runs on AudioSwitchProcessor.
// Test with this, not kind == AudioSwitch.
[[nodiscard]] inline bool nodeKindUsesAudioSwitchEngine (NodeKind kind) noexcept
{
    return kind == NodeKind::AudioSwitch || kind == NodeKind::ModSwitch;
}

[[nodiscard]] inline bool nodeKindIsTunnel (NodeKind kind) noexcept
{
    return kind == NodeKind::TunnelIn || kind == NodeKind::TunnelOut;
}

// Per-kind port ids: retyping drops old cables.
[[nodiscard]] inline PortId tunnelPortIdForKind (PortKind kind) noexcept
{
    switch (kind)
    {
        case PortKind::Audio:   return 1;
        case PortKind::Midi:    return 2;
        case PortKind::Control: return 3;
    }
    return 1;
}

// Shared by buildDescriptor and setTunnel.
[[nodiscard]] inline PortDescriptor tunnelPortDescriptor (NodeKind tunnelKind, PortKind kind)
{
    const bool isIn = tunnelKind == NodeKind::TunnelIn;
    const juce::String base = kind == PortKind::Audio ? "Audio" : (kind == PortKind::Midi ? "MIDI" : "Mod");

    PortDescriptor port;
    port.id = tunnelPortIdForKind (kind);
    port.name = base + (isIn ? " In" : " Out");
    port.kind = kind;
    port.direction = isIn ? PortDirection::In : PortDirection::Out;
    port.channels = kind == PortKind::Audio ? 2 : 0;
    return port;
}

// Native Control Out range, see PortDescriptor::controlRangeMin.
//
// Sources are bipolar [-1, 1], except Envelope and buttons.
// Those publish [0, 1], so idle adds nothing.
// The unipolar toggle then gives upward modulation.
//
// Shared so create and load can't drift.
// Defined in Source/Nodes/NodeKindTraits.h.

// Whether a port sums wider sources, see PortDescriptor::sumsWiderSources.
// Shared so create and load can't drift.
// Only Oscillator's FM In, port 3, today.
// Defined in Source/Nodes/NodeKindTraits.h.

// Which kinds may sit inside a graph cycle.
// Their input and output halves are separate nodes.
// Defined in Source/Nodes/NodeKindTraits.h.

// Kinds owning samplePath/sampleFileName. Path only persists.
// Defined in Source/Nodes/NodeKindTraits.h.

// How MidiSwitch picks the next input.
// Manual queueing works in every mode, on grid.
// Sequence follows song position from bar 1.
// A manual pick goes "live" until resume is queued.
// Trigger In notes only arm; the grid commits.
// Several arms before a boundary compound.
//
// DESIGN NOTE: Sequence was "Rotation".
// Value 1 and persisted "rotation" names are unchanged.
enum class MidiSwitchMode { Manual, Sequence, Random, Trigger };

// The "Stop" pick, queued like an input click.
// Pauses mode logic until a real input is picked.
// Arrangement lane entries still take over.
// Mirrored by midiSwitchShared.ts SWITCH_STOP_PORT_ID.
inline constexpr PortId switchStopPortId = 0xFFFF;

// Ends live mode at the next Quantize boundary.
// Mirrored by midiSwitchShared.ts SWITCH_RESUME_PORT_ID.
inline constexpr PortId switchResumeSequencePortId = 0xFFFE;

// Sequence step lengths: sixteenth granularity, minimum one.
inline constexpr double minSequenceStepBeats = 0.25;
inline constexpr double maxSequenceStepBeats = 1024.0;
[[nodiscard]] inline double snapSequenceStepBeats (double beats) noexcept
{
    if (! (beats > 0.0))
        return minSequenceStepBeats;
    const double sixteenths = std::round (beats / minSequenceStepBeats);
    return std::clamp (sixteenths * minSequenceStepBeats, minSequenceStepBeats, maxSequenceStepBeats);
}

// True for a default input name like "MIDI In 3".
// Removal renumbers only these. `prefix` includes the space.
[[nodiscard]] inline bool isDefaultSwitchInputName (const juce::String& name, const juce::String& prefix)
{
    if (! name.startsWith (prefix))
        return false;
    const auto rest = name.substring (prefix.length());
    return rest.isNotEmpty() && rest.containsOnly ("0123456789");
}

// One Sequence/Trigger step. Trigger ignores lengthBeats.
// Old `lengthBars` saves convert on load.
struct MidiSwitchRotationStep
{
    PortId inputPort = 0;
    double lengthBeats = 4.0;
};

// Random mode's relative weight, normalized at pick time.
struct MidiSwitchInputWeight
{
    PortId inputPort = 0;
    float weight = 1.0f;
};

// AudioSwitch counterpart of MidiSwitchMode.
enum class AudioSwitchMode { Manual, Sequence, Random, Trigger };

// AudioSwitch counterpart of MidiSwitchRotationStep.
struct AudioSwitchRotationStep
{
    PortId inputPort = 0;
    double lengthBeats = 4.0;
};

// AudioSwitch counterpart of MidiSwitchInputWeight.
struct AudioSwitchInputWeight
{
    PortId inputPort = 0;
    float weight = 1.0f;
};

// One pattern note, in beats, so tempo reflows it.
struct MidiNoteDescriptor
{
    int pitch = 60;              // MIDI note number, middle C = 60.
    double startBeat = 0.0;      // offset from pattern start.
    double lengthBeats = 0.25;   // a sixteenth at 4/4.
    float velocity = 1.0f;
    // Play probability, Sequencer only. Saved when below 1.
    float chance = 1.0f;
    // Sequencer only: hits 1..4 and pass condition.
    // Saved only when non-default.
    int ratchet = 1;
    int condition = 0;
    // Sequencer only: 1 ties into the next step.
    int link = 0;
    // Stable per-pattern id; 0 is unassigned.
    int id = 0;

    bool operator== (const MidiNoteDescriptor&) const = default;
};

// An extra lane under Piano Roll notes.
// CC/bend lanes send MIDI; mod lanes are Control Outs.
// Values are [0, 1]; points loop with the pattern.
struct PianoRollLanePoint
{
    double beat = 0.0;
    float value = 0.0f;
    float tension = 0.0f;
    bool operator== (const PianoRollLanePoint&) const = default;
};

enum class PianoRollLaneKind { Cc = 0, PitchBend = 1, Mod = 2 };

struct PianoRollLane
{
    int id = 1;   // 1..maxPianoRollLanes, stable, unique in node.
    PianoRollLaneKind kind = PianoRollLaneKind::Cc;
    int cc = 1;   // Cc lanes only, 0..127.
    std::vector<PianoRollLanePoint> points;   // sorted by beat.
    bool operator== (const PianoRollLane&) const = default;
};

inline constexpr int maxPianoRollLanes = 8;
inline constexpr int maxPianoRollLanePoints = 512;

// A mod lane's port id, far above MIDI ports.
[[nodiscard]] inline constexpr PortId portIdForPianoRollLane (int laneId) noexcept { return (PortId) (100 + laneId); }

// Assigns unique ids deterministically, in list order.
// Matches pianoRollShared.tsx withNoteIds.
inline void assignMissingNoteIds (std::vector<MidiNoteDescriptor>& notes)
{
    int maxId = 0;
    for (const auto& n : notes)
        maxId = n.id > maxId ? n.id : maxId;

    // Sorted and binary searched, so big patterns stay cheap.
    std::vector<int> seen;
    seen.reserve (notes.size());
    for (auto& n : notes)
    {
        auto at = std::lower_bound (seen.begin(), seen.end(), n.id);
        if (n.id <= 0 || (at != seen.end() && *at == n.id))
        {
            n.id = ++maxId;
            at = seen.end();   // maxId grows, so it sorts last.
        }
        seen.insert (at, n.id);
    }
}

// One CurveLfo breakpoint. x in [0, 1), unique, sorted.
// y is [-1, 1]. `curve` bends the following segment.
// One tension handle can't fold the curve back in x.
// Oscillator's Custom waveform reuses it.
struct CurveLfoPoint
{
    float x = 0.0f;
    float y = 0.0f;
    float curve = 0.0f;

    bool operator== (const CurveLfoPoint&) const = default;
};

// How a clip fills lengthBeats at project tempo.
// Natural plays at the file's own rate.
enum class StretchMode { Natural, Resample, Wsola, PhaseVocoder };

// A clip on an AudioLoop track. Positions are beats.
// sourceOffsetSeconds trims within the source file.
// Only the file path is persisted.
// lengthBeats is the cut; it never sets stretch ratio.
// stretchBpm sets it; 0.0 means unset, i.e. bypass.
struct AudioLoopClipDescriptor
{
    juce::String samplePath;
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    double sourceOffsetSeconds = 0.0;
    StretchMode stretchMode = StretchMode::Natural;
    double stretchBpm = 0.0;   // 0.0 = unset, bypass.
    // Plays a cached reversed buffer, so DSP is unchanged.
    // sourceOffsetSeconds is measured against that buffer.
    bool reversed = false;

    // Semitones, clamped [-24, +24]. Keeps clip timing.
    // Pitched Natural clips use the stretch engine.
    double pitchSemitones = 0.0;

    // dB, converted to linear on the message thread.
    // The audio thread never calls pow().
    double gainDb = 0.0;   // [-60, +12]; -60 is silence.

    // Fades are in beats, in every stretchMode.
    double fadeInBeats = 0.0;    // 0 = no fade.
    double fadeInCurve = 0.0;
    double fadeOutBeats = 0.0;   // 0 = no fade.
    double fadeOutCurve = 0.0;

    // Muted clips are skipped, not deleted.
    bool muted = false;

    // Display only. Empty means file name and track colour.
    juce::String name;
    juce::String colour;

    bool operator== (const AudioLoopClipDescriptor&) const = default;
};

// One AudioLoop track. Array position is its identity.
// Its port and JUCE bus key off it.
struct AudioLoopTrackDescriptor
{
    std::vector<AudioLoopClipDescriptor> clips;   // not necessarily sorted by startBeat.

    // Mute/solo resolve to audibility on the message thread.
    // See AudioLoopProcessor::ResolvedTrack::audible.
    bool muted = false;
    bool soloed = false;

    // Display only. Empty means "Track N", palette colour.
    juce::String name;
    juce::String colour;

    bool operator== (const AudioLoopTrackDescriptor&) const = default;
};

// A ButtonMacro button. `id` is stable, lowest-free reused.
// Port ids derive from it.
struct ButtonMacroButton
{
    uint32_t id = 0;
    juce::String name;
};

// One Resampler segment: a range in the session WAV.
// Only samplePath persists; audio reloads from disk.
// Timing is captured once, never re-derived from tempo.
struct ResamplerSection
{
    juce::String name;              // renameable, defaults to file stem plus number.
    juce::String samplePath;        // the session WAV, sole persisted truth.

    // Start within the file. 0 loads old saves unmigrated.
    double startSeconds = 0.0;

    double lengthBeats = 0.0;       // musical length.

    // Length being cut; partials are shorter.
    // Sizes the waveform box. 0 means none.
    double nominalLengthBeats = 0.0;

    double sourceBpm = 0.0;         // capture tempo, reserved for stretch.
    double durationSeconds = 0.0;   // from startSeconds forward.

    // Audio before startSeconds that negative Start Offset reaches.
    double preRollSeconds = 0.0;
};

// One DrumKit pad. Only samplePath persists.
// Empty name derives from the file name.
struct DrumPadDescriptor
{
    juce::String samplePath;
    juce::String name;

    bool operator== (const DrumPadDescriptor&) const = default;
};

inline constexpr int kDrumKitPadCount = 16;

struct NodeDescriptor
{
    NodeId id = invalidNodeId;
    NodeKind kind = NodeKind::Gain;
    std::vector<PortDescriptor> ports;
    std::vector<ParamDescriptor> params;

    // invalidNodeId means project root.
    NodeId parentGroupId = invalidNodeId;

    // Display name for any kind; empty means default label.
    // Persisted as "groupName" to avoid format churn.
    juce::String name;

    // Per-node accent as "#rrggbb". Empty means default.
    // Unlike noteColor, a literal colour, not a key.
    juce::String nodeColor;

    // Editor view state as frontend-owned JSON, never parsed.
    // Never undo-tracked. Mirrored in ui/src/types.ts.
    juce::String editorView;

    // Tunnel channel name; empty is unlinked. Pre-trimmed.
    juce::String tunnelChannel;

    // Plugins with more than one input bus only.
    std::vector<PluginBusDescriptor> pluginInputBuses;
    juce::Point<float> canvasPosition;    // UI concern but stored here so.
                                           // layout survives reloads.

    // Referenced in the Overview canvas. Any kind.
    bool inOverview = false;

    // Overview position, independent of canvasPosition.
    juce::Point<float> overviewPosition;

    // populated only when kind == PluginInstance
    juce::String pluginIdentifier;
    // Saved as int. 1 was AU, never written.
    enum class Format { VST3 = 0, CLAP = 2 } pluginFormat {};

    // DESIGN NOTE: captured at load for the device header.
    juce::String pluginName;
    juce::String pluginVendor;

    // getStateInformation() snapshot, filled only around save/load.
    // Not kept in sync with the live plugin.
    juce::MemoryBlock pluginState;

    // Hosted out of process via SandboxedPluginNode.
    // Persisted so reload keeps the isolation.
    bool sandboxed = false;

    // Plugin renders only on the audio thread.
    // For plugins that break on worker threads. Persisted.
    bool audioThreadOnly = false;

    // frozenBy names a frozen set's target; targets self.
    // Members are suspended; a hidden player replaces output.
    // freeze* fields are set on targets only.
    // freezeLengthBeats > 0 marks a target.
    NodeId frozenBy = invalidNodeId;
    juce::String freezeFile;
    double freezeStartBeats = 0.0;
    double freezeLengthBeats = 0.0;
    int freezeStartBar = 0;   // 0-based, display only.
    int freezeBars = 0;

    [[nodiscard]] bool isFrozen() const noexcept { return frozenBy != 0; }
    [[nodiscard]] bool isFreezeTarget() const noexcept { return frozenBy == id && freezeLengthBeats > 0.0; }

    // Copies, pastes and presets are never frozen.
    void clearFreeze()
    {
        frozenBy = invalidNodeId;
        freezeFile = {};
        freezeStartBeats = freezeLengthBeats = 0.0;
        freezeStartBar = freezeBars = 0;
    }

    // Pattern of PianoRoll, Sequencer or MidiRecorder.
    // Sequencer: pitch forced to 60, length is Decay.
    // MidiRecorder: last take, never played back.
    std::vector<MidiNoteDescriptor> midiNotes;
    double patternLengthBeats = 16.0;   // loops, four bars at 4/4.
    // PianoRoll only: CC, pitch-bend and mod lanes.
    std::vector<PianoRollLane> pianoRollLanes;

    // CurveLfo waveform or Saturation Custom curve.
    // Sorted by x, 1..CurveLfoProcessor::maxPoints.
    // Saturation: x 0..1 is input -1..+1, endpoints fixed.
    std::vector<CurveLfoPoint> curvePoints;

    // Oscillator Custom waveform, same contract as curvePoints.
    // The processor pre-renders it to a wavetable.
    // Mirrored in ui/src/types.ts.
    std::vector<CurveLfoPoint> oscillatorWaveform;

    // Sampler's file path; only the path persists.
    // sampleFileName is display only.
    juce::String samplePath;
    juce::String sampleFileName;

    // DrumKit pads; pad i answers note 36 + i.
    std::array<DrumPadDescriptor, kDrumKitPadCount> drumPads {};

    // PianoInput's device. Only the id is authoritative.
    // The name labels unplugged devices.
    // ProjectController opens it on the message thread.
    juce::String midiInputDeviceId;
    juce::String midiInputDeviceName;

    // MidiOutput's device, same contract as above.
    juce::String midiOutputDeviceId;
    juce::String midiOutputDeviceName;

    // MidiSwitch per-input data; mode/grid are params.
    std::optional<PortId> midiSwitchActiveInput;   // authoritative current input, for display/persistence.
    std::optional<PortId> midiSwitchQueuedInput;   // pending manual switch.
    std::vector<MidiSwitchRotationStep> midiSwitchRotation;
    std::vector<MidiSwitchInputWeight> midiSwitchWeights;

    // AudioLoop tracks; array order is identity.
    std::vector<AudioLoopTrackDescriptor> audioLoopTracks;
    double audioLoopLengthBeats = 16.0;   // node-level, like patternLengthBeats.

    // AudioSwitch fields, shared by ModSwitch.
    // Serialization puts MIDI/audio on the same wire keys.
    std::optional<PortId> audioSwitchActiveInput;
    std::optional<PortId> audioSwitchQueuedInput;
    std::vector<AudioSwitchRotationStep> audioSwitchRotation;
    std::vector<AudioSwitchInputWeight> audioSwitchWeights;

    // Button Macro buttons in declaration order.
    // Ports: Control Out 2*id-1, Midi Out 2*id.
    std::vector<ButtonMacroButton> buttonMacroButtons;

    // Note content. noteColor is a token KEY.
    // Width/height persist the user's resize.
    juce::String noteText;
    int          noteFontSize = 13;
    juce::String noteColor { "neutral" };
    float        noteWidth  = 240.0f;
    float        noteHeight = 140.0f;

    // Meter box size. Separate from noteWidth to avoid migration.
    // 364 tall fits the Level view without clipping.
    float meterWidth  = 280.0f;
    float meterHeight = 364.0f;

    // PianoRoll box size, undoable. Scroll is view state.
    float pianoRollWidth   = 340.0f;
    float pianoRollHeight  = 260.0f;
    float pianoRollScrollX = 0.0f;
    float pianoRollScrollY = 0.0f;

    // Resampler sections, oldest first. -1 selects nothing.
    // This index is authoritative, not the mirrored param.
    std::vector<ResamplerSection> resamplerSections;
    int resamplerSelectedSection = -1;
};

struct Edge
{
    EdgeId id = invalidEdgeId;
    NodeId fromNode = invalidNodeId; PortId fromPort = 0;
    NodeId toNode   = invalidNodeId; PortId toPort   = 0;

    // Control edges: bipolar depth relative to range.
    // delta = amount * mod * length/2. 0 starts inert.
    float amount = 0.0f;

    // Control edges: remap source to [0, 1].
    // The target then only moves upward.
    // Default false keeps old projects unchanged.
    bool unipolar = false;
};

[[nodiscard]] inline bool portKindsCompatible (PortKind sourceKind, PortKind destKind) noexcept
{
    // Same kind only, no implicit conversion.
    return sourceKind == destKind;
}

} // namespace loom
