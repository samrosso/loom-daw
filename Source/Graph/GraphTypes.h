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

// Reserved as "no node/edge" — GraphModel::connect() and ProjectState's
// mirrored operations return this on validation failure instead of throwing,
// so the common case (user dragged to an incompatible port) doesn't need
// exception handling at every call site.
inline constexpr NodeId invalidNodeId = 0;
inline constexpr EdgeId invalidEdgeId = 0;

enum class PortKind { Audio, Midi, Control };   // Control = block-rate modulation/automation
enum class PortDirection { In, Out };

// Shared ParamDescriptor id for the "Quality" (Low / High) stepped param
// carried by the per-sample Control-rate modulation SOURCE nodes (Lfo,
// NoiseModulator, Envelope, CurveLfo). Macro is a deliberately FLAT source
// (its processBlock fills a whole block with one repeated value) so it does
// not carry this. Low (0) = the router's existing auto per-block/per-sample
// delivery; High (1) = force a per-sample ramp into the target and bypass
// its smoothing entirely. Deliberately well above every source's own small
// param-id range and above Mixer's muteParamBase (100), so it never
// collides with a real DSP param id.
inline constexpr uint32_t kControlSourceQualityParamId = 500;

// Shared ParamDescriptor ids for the Meter/Output Level view's own controls
// (Scale/Ballistics/Target, see the removed spec 2026-08-30-meter-node-views-design (git history)'s "Params" section) - both NodeKind::Meter and
// NodeKind::Output declare a param under each of these same three ids, read
// by the one shared AdvancedDbMeter widget (ui/src/nodes/meterShared.tsx)
// regardless of which node kind it's rendering for. Well above every real
// DSP param's own id range and above kControlSourceQualityParamId (500), so
// neither collides with a real processor param id.
inline constexpr uint32_t kMeterScaleParamId = 600;
inline constexpr uint32_t kMeterBallisticsParamId = 601;
inline constexpr uint32_t kMeterTargetParamId = 602;

// The five-view tab row's own stepped selection (Level, Spectrum,
// Loudness, Stereo, Scope; seven views until the 2026-12 Meter update merged
// Spectrogram into Spectrum and Correlation/Gonio into Stereo). NodeKind::Meter only -
// NodeKind::Output never declares this id, since Output has no tab strip
// (per the spec's own scope cut). Read by MeterProcessor::setParamValue
// (Source/Nodes/MeterProcessor.h) to select which analysis view is active.
inline constexpr uint32_t kMeterViewParamId = 603;

// Spectrum view controls (Meter node views design Phase 3, "Spectrum
// family") - both purely frontend re-shapings of the already-pushed `bands`
// array (see MeterProcessor's own comment), no backend DSP reads either.
// NodeKind::Meter only, same "Output has no tab strip" scope cut as View.
// SpectrumSlope: 4 choices, 0/3/4.5/6 dB/oct tilt (stepped index 0..3).
// SpectrumHold: 2 choices, Off/On (stepped index 0..1).
inline constexpr uint32_t kMeterSpectrumSlopeParamId = 604;
inline constexpr uint32_t kMeterSpectrumHoldParamId = 605;

// Oscilloscope/Loudness view controls (Meter node views design Phase 4,
// "Remaining views"). NodeKind::Meter only, same "Output has no tab strip"
// scope cut as View.
// ScopeWindow: continuous, milliseconds - ScopeCapture's own capture window
// length (Source/Nodes/Analysis/ScopeCapture.h). Read by MeterProcessor::
// setParamValue and forwarded to ScopeCapture::setWindowMs, unlike every
// other Meter param below this point, which are purely frontend re-shapings
// with no backend DSP behind them.
inline constexpr uint32_t kMeterScopeWindowParamId = 606;
// LoudnessTarget: stepped, 4 choices (-14/-16/-23/-24 LUFS) - purely a display
// target line for the Loudness view (LoudnessView.tsx), same "known id,
// deliberately no-op backend-side" contract Scale/Ballistics/Target already
// use - LoudnessMeter's own integration runs unconditionally regardless of
// which target the user is comparing it against.
inline constexpr uint32_t kMeterLoudnessTargetParamId = 607;

// Meter node polish round 2 (user-reported): Scope tempo sync + quality,
// Spectrum quality + shape. NodeKind::Meter only, same "Output has no tab
// strip" scope cut as View.
//
// ScopeSync/ScopeDivision/ScopeMod: the same Sync/Division/Mod trio
// DelayProcessor's own params already establish (ui/src/lib/length/
// lengthUnits.ts's NOTE_DIVISIONS_BEATS/NOTE_MOD_MULTIPLIER tables, stepped
// index 0..9 / 0..2) - unlike every other Meter param, these DO have real
// backend behaviour: MeterProcessor::processBlock resolves them plus the
// live playhead BPM into a window length each block and forwards it to
// ScopeCapture::setWindowMs, the same "processor owns sync resolution"
// shape DelayProcessor::processBlock already uses (see that file's own
// resolveDelayMs). ScopeWindow (606, above) stays the free-running ms value,
// used only while ScopeSync is Off.
inline constexpr uint32_t kMeterScopeSyncParamId = 608;
inline constexpr uint32_t kMeterScopeDivisionParamId = 609;
inline constexpr uint32_t kMeterScopeModParamId = 610;
// ScopeQuality: stepped, Low/High (index 0/1) - Low keeps ScopeCapture's
// original 128 min/max pairs per capture; High asks for kMeterScopeFrameCountMax
// (512) instead. Real backend behaviour: MeterProcessor::setParamValue
// forwards it to ScopeCapture::setResolution.
inline constexpr uint32_t kMeterScopeQualityParamId = 611;
// SpectrumQuality: stepped, Low/High (index 0/1) - selects which of
// MeterProcessor's two SpectrumAnalyzer instances (order 11/2048-point,
// order 13/8192-point) is fed and read; the bigger FFT is the low-frequency
// resolution fix (bins go from ~21Hz to ~5Hz wide), at the cost of a longer
// settle time (~185ms) before the first transform. Real backend behaviour.
inline constexpr uint32_t kMeterSpectrumQualityParamId = 612;
// SpectrumShape: stepped, Curve/Bars/Sono (index 0..2) - purely a frontend redraw
// of the already-published `bands` array (ui/src/nodes/meter/
// SpectrumView.tsx), no backend DSP involved, same "known id, deliberately
// no-op" contract Scale/Ballistics/Target already use.
inline constexpr uint32_t kMeterSpectrumShapeParamId = 613;

// ResetOnPlay: stepped, Off/On (index 0/1). Real backend behaviour: while
// On, MeterProcessor::processBlock resets integrated loudness, LRA and the
// true-peak max on the transport's stop-to-play edge (not on a loop wrap or
// a seek, where the transport keeps playing).
inline constexpr uint32_t kMeterResetOnPlayParamId = 614;

// ChannelMode: stepped, Stereo/Mid-Side (index 0/1). Real backend
// behaviour: in Mid/Side, MeterProcessor meters Mid (L+R)/2 and Side
// (L-R)/2 for peak, RMS and the ballistic level, and feeds a second
// spectrum analyzer with Side. Clips and true peak stay on L/R, the samples
// that actually leave the node.
inline constexpr uint32_t kMeterChannelModeParamId = 615;
// SpectrumSpeed: stepped, Fast/Medium/Slow (index 0..2): how fast a band
// falls, 0.35 / 1 / 3 s to drop 60 dB (SpectrumAnalyzer::setReleaseSeconds).
inline constexpr uint32_t kMeterSpectrumSpeedParamId = 616;
// SpectrumRange: stepped, 60/80/100 dB (index 0..2), display only: the
// Spectrum view's floor.
inline constexpr uint32_t kMeterSpectrumRangeParamId = 617;

// Highest Meter param id. Every id from kMeterScaleParamId up to this one is
// view state (isViewStateParam). Bump it when a Meter param is appended.
inline constexpr uint32_t kMeterLastParamId = kMeterSpectrumRangeParamId;

// Band count MeterProcessor's own SpectrumAnalyzer publishes (every shape of
// the Spectrum view, Sono included, draws this one array - see the design spec's "Backend:
// MeterProcessor" section). Deliberately finer than FilterProcessor's own
// spectrumBandCount (24) - 96 reads well both as spectrum bars and as
// spectrogram rows. Shared here so ProjectController::MeterNodeChange and
// MeterProcessor size the same array from one constant.
inline constexpr int kMeterSpectrumBandCount = 96;

// Fixed point counts for the Oscilloscope/Goniometer views (Phase 4) -
// shared the same way kMeterSpectrumBandCount is, so ProjectController::
// MeterNodeChange, MeterProcessor, and their backing analysis units
// (ScopeCapture/StereoAnalyzer) all size from one constant. Unlike
// kMeterSpectrumBandCount, neither is a constructor argument anywhere -
// both are fixed by the design spec itself ("decimates it to a fixed 128
// min/max pairs", "decimated to a fixed 192 per block"), so both units
// declare them as compile-time constants rather than taking them as ctor
// parameters.
inline constexpr int kMeterScopeFrameCount = 128;
// The Scope Quality "High" setting's own frame count (kMeterScopeQualityParamId,
// above) - ScopeCapture always allocates/stores this many slots (its own
// prepare() sizes for the worst case, never reallocates), but only ever
// publishes/pushes kMeterScopeFrameCount (Low) or this many (High), chosen
// by ScopeCapture::setResolution - see that class's own comment.
inline constexpr int kMeterScopeFrameCountMax = 512;
inline constexpr int kMeterGoniometerPointCount = 192;

// This app's fixed dBFS span for every Level-view gauge - kept numerically
// identical to ui/src/nodes/meterShared.tsx's own METER_FLOOR_DB/
// METER_CEILING_DB (same hand-sync caveat as every other frontend/backend
// pair in this codebase). +3, not the conventional 0dBFS ceiling, matches
// MixerProcessor::maxLevelDb - see that frontend file's own comment for why.
inline constexpr float kMeterFloorDb = -60.0f;
inline constexpr float kMeterCeilingDb = 3.0f;

struct PortDescriptor
{
    PortId id = 0;
    juce::String name;
    PortKind kind = PortKind::Audio;
    PortDirection direction = PortDirection::In;
    int channels = 2;   // meaningful for PortKind::Audio only

    // Opt-in per-port flag, meaningful only for PortKind::Audio +
    // PortDirection::In. Default false: a source wider than this port's own
    // `channels` truncates to this port's channel count, same as always
    // (GraphModel::wireLiveConnection's ordinary min()-based wiring loop).
    // When explicitly set true, a wider source instead sums its extra
    // channels down into this port's channels (via multiple
    // AudioProcessorGraph::addConnection calls landing on the same
    // destination channel — AudioProcessorGraph accumulates these natively,
    // same mechanism the Mixer node relies on to combine channel strips).
    // Deliberately NOT inferred from `channels == 1` alone: a dynamically
    // built plugin-hosting port (ProjectController::buildPluginAudioPorts,
    // derived from the plugin's own live JUCE bus layout) can also end up
    // 1-channel (a mono main bus, or an enabled mono sidechain bus) with no
    // approved decision about whether summing vs. truncating is the right
    // behavior for it — see the oscillator-FM feature's post-ship review,
    // which caught channel-count alone silently widening this to plugin
    // ports nobody had signed off summing into. Currently set true only on
    // Oscillator's FM In, the one port with an actual approved "sum L+R"
    // decision behind it (the removed spec 2026-08-24-oscillator-fm-design (git history)).
    //
    // Never hand-written at a call site: which ports opt in is decided in
    // exactly one place, portSumsWiderSources() (this file, just below
    // controlSourceRange()), which both the live-descriptor builder and the
    // project-load/undo rebuild path call. See that function's own comment.
    bool sumsWiderSources = false;

    // Meaningful only for PortKind::Control + PortDirection::Out — the
    // actual native value range this source publishes into its
    // SourceValueBlock cell (see ModulationRouter.h). Derived purely from
    // the owning node's NodeKind via controlSourceRange() (this file, just
    // below NodeKind) — computed once at construction and recomputed
    // identically on every project load, never itself persisted, same
    // "derived, not a second source of truth" precedent
    // ParamDescriptor::logarithmic already established.
    //
    // Every current Control source (Lfo/NoiseModulator/Macro) publishes
    // [-1, 1] — see controlSourceRange()'s own comment for why that's now a
    // project-wide constant rather than something that varies per NodeKind,
    // and why this field (and the normalization it drives in
    // ModulationRouter::deliverBlock()) still exists even though it's
    // currently a no-op for every real source: it's what makes a
    // unipolar-toggled Control edge normalize against whichever source is
    // ACTUALLY wired in rather than an assumption baked into the math, the
    // gap a real, user-reported bug (Macro's knobs used to be unipolar
    // [0, 1], and code that assumed [-1, 1] silently mishandled them —
    // see MacroProcessor.h's own DESIGN NOTE) exposed. Kept as real,
    // per-source declared metadata rather than removed now that it's
    // constant, so a future source publishing a different native range
    // again doesn't need this mechanism reinvented.
    float controlRangeMin = -1.0f;
    float controlRangeMax = 1.0f;
};

// M11: static info about one of a plugin's declared *input* buses beyond
// the main one (bus index 0), which is always folded into the plain
// "Audio In" port. A disabled bus has no live channels and thus no
// PortDescriptor of its own — this is what the UI uses to offer an
// "enable sidechain"-style toggle for it. Output buses are out of scope;
// sidechain is an input-side concept, and the host-driven toggle this
// backs is the only mechanism that can actually route audio into it (see
// ProjectController::buildPluginAudioPorts's own comment for why a
// plugin's own GUI toggling this itself can't be detected reliably).
struct PluginBusDescriptor
{
    int busIndex = 0;          // juce::AudioProcessor input-bus index, never 0 (see AudioProcessor::Bus::isMain())
    juce::String name;         // the bus's own declared name, e.g. "Sidechain"
    int defaultChannels = 2;
    bool enabled = false;
};

struct ParamDescriptor
{
    uint32_t id = 0;                          // the plugin's own native param id
    juce::String name;
    float defaultValue = 0.0f;
    juce::Range<float> range { 0.0f, 1.0f };
    bool exposed = false;                     // shown as a knob directly on the node
    std::optional<PortId> mappedControlPort;  // set => an incoming Control edge
                                               // additively modulates this param on
                                               // top of defaultValue (see
                                               // ModulationRouter) — the knob stays
                                               // live-draggable as the base value
    bool stepped = false;                     // a discrete choice (e.g. Filter's
                                               // Mode), not a continuous value —
                                               // GraphModel::setControlTarget refuses
                                               // to make one of these a modulation
                                               // target, since continuously modulating
                                               // a discrete choice is DSP-unstable

    // True for a perceptually-logarithmic param (frequency/cutoff, gain/
    // level/volume) — set from the param's own name via isLogarithmicParamName
    // (this file, just below), both at construction (ProjectController::
    // buildDescriptor, GraphModel::addMixerInput) and afresh on every
    // project load (ProjectState's Param-child parsing) rather than
    // persisted into the project XML — it's fully derived from the
    // name/range that already are persisted, so storing a second copy of the
    // same decision would only be a way for it to go stale if the heuristic
    // ever changes. Deliberately NEVER set for a plugin's own parameter
    // (ProjectController::buildPluginDescriptor leaves this false; ProjectState's
    // loader gates the same recomputation on NodeKind::PluginInstance) — a
    // plugin's host-normalized [0,1] range gives the name-based heuristic
    // nothing trustworthy to go on, since the plugin's own mapping from that
    // normalized value to a real frequency/level may already be
    // logarithmic, and stacking Loom's own log curve on top of one the
    // plugin already applied is wrong more often than it's right.
    // Two consumers share this one flag rather than each guessing
    // independently: ModulationRouter::deliverBlock applies an incoming
    // Control edge's depth as a fraction of this param's logarithmic sweep
    // (a consistent percentage of the knob's rotation) instead of a fixed
    // linear amount of the raw range — the latter made a modulation's
    // apparent "speed" change depending on where the base value sat (barely
    // audible high up a frequency range, huge down low) since a fixed Hz
    // offset is a wildly different fraction of an octave depending on
    // register; and ui/src/lib/knob/Knob.tsx's own `logarithmic` prop, which
    // used to be a frontend-only name/range heuristic
    // (DeviceNode.tsx's now-removed isLogarithmicParam) with no backend
    // equivalent — this field is that missing backend metadata, and the
    // frontend now just reads it instead of re-guessing.
    bool logarithmic = false;

    // Knob double-click-to-reset: the value this param started at when the
    // node was first created (or a plugin first loaded) — set once, at
    // construction (ProjectController::buildDescriptor/buildPluginDescriptor),
    // and never touched again. Unlike defaultValue above, which despite its
    // name IS the live current value (GraphModel::setParam mutates it on
    // every knob drag/automation write), this field stays fixed for the
    // node's whole lifetime so a knob always has something real to snap back
    // to. Deliberately a separate field rather than reusing/renaming
    // defaultValue's long-established "current value" meaning throughout
    // this codebase.
    float resetValue = 0.0f;

    // Node grouping: true on a MEMBER node's own param once the user has
    // exposed it onto its parent Group's own knob strip (the "grp" button
    // next to "mod" in ParamKnob — see GraphModel::setGroupParamExposed).
    // Purely a UI-state flag mirroring whether a matching entry currently
    // exists in the parent Group's own params list — distinct from `exposed`
    // above, which is an unrelated "shown as a knob on the SAME node" flag.
    bool exposedToGroup = false;

    // Node grouping: populated only on a GROUP's own mirrored copy of a
    // member's exposed param — the real node/param a write to this knob
    // should redirect to, since NodeKind::Group has no live processor of
    // its own to push a value into (see its own comment). Set together,
    // always both-or-neither. See GraphModel::setParam's Group-redirect
    // branch.
    std::optional<NodeId> groupExposedFromNode;
    std::optional<uint32_t> groupExposedFromParam;
};

// Decides ParamDescriptor::logarithmic (see that field's own comment) from a
// param's name and the start of its range — the DAW-standard set of names
// people expect a knob to sweep logarithmically for: sustain (an ADSR
// Sustain is a 0..1 linear amplitude level) and frequency/cutoff/hz
// (perceived pitch is ~log of Hz). volume/gain/level are deliberately NOT
// in the list: every native gain param is dB now (gain units pass), and a
// dB value is already a log scale, so a log knob curve on top of it would
// be wrong. Compressor's Makeup Gain (0..+24 dB) is the case the range
// check alone could not catch. Never applied to a bipolar range (Pan's -1..1,
// Chorus Feedback's -0.9..0.9) — a negative-to-positive sweep has no
// single-signed log curve. A free inline function here, not a private
// helper duplicated per call site, specifically so ProjectController
// (setting ParamDescriptor::logarithmic on a freshly-created param) and
// ProjectState (recomputing it fresh from the loaded name/range on every
// project load, rather than persisting a second, potentially-stale copy of
// the same decision into the project XML) can't drift from each other.
//
// The Envelope node's own "Sustain" is deliberately EXCLUDED from this by
// its two call sites (a user toggle, EnvelopeProcessor::sustainLogParamId,
// decides it instead) — see ProjectController::buildDescriptor's tail loop.
inline bool isLogarithmicParamName (const juce::String& name, float rangeStart)
{
    if (rangeStart < 0.0f)
        return false;

    // "q": a filter bandwidth (Parametric EQ's per-band Q, 0.1..18) is
    // perceived as a ratio, so it sweeps logarithmically like a frequency.
    for (const auto* keyword : { "sustain", "freq", "frequency", "cutoff", "hz", "q" })
        if (name.containsWholeWordIgnoreCase (keyword))
            return true;

    return false;
}

enum class NodeKind
{
    // RetiredTrack, RetiredSend and RetiredReturn were never-implemented
    // Track/Send/Return placeholders, removed because Loom replaces the
    // track-plus-mixer layout with the node graph. The slots stay so every
    // later kind keeps its saved int. Nothing ever created them, so no
    // save holds one and no migration is needed.
    RetiredTrack, Gain, Pan, Mixer, RetiredSend, RetiredReturn, Lfo,

    // A tempo-synced, MIDI-gated ADSR-shaped control-rate source — see
    // EnvelopeProcessor.h. NOT free-running like Lfo just above: this node
    // sits idle until a Note On on its "Retrigger" input starts it, at which
    // point it runs Attack -> Decay -> Sustain, genuinely HOLDING at
    // Sustain's level for as long as any note stays held, then Release once
    // the last note lifts, after which it holds at 0 until the next Note
    // On restarts it from Attack again — the same held-note-gated contract
    // SamplerProcessor's own per-voice ADSR uses. Attack/Decay/Release each
    // resolve their own independent duration (Free ms or tempo-synced note
    // length); Sustain is a level, not a time. The one real behavioural
    // difference from every other current Control source: its Mod Out
    // genuinely publishes its native unipolar [0, 1] range rather than the
    // [-1, 1] every other source agrees on — see controlSourceRange()'s own
    // comment just below for why that's actually load-bearing, not just
    // cosmetic.
    Envelope,

    // A free-running or tempo-synced control-rate source whose waveform is
    // a user-drawn curve rather than one of Lfo's fixed formulas — see
    // CurveLfoProcessor.h. Same Rate/Sync cycle-period mechanism, Phase
    // param, and real MIDI "Retrigger" input as Lfo, and the same default
    // bipolar [-1, 1] Mod Out (unlike Envelope just above); what replaces
    // Lfo's Waveform enum is the node's own CurveLfoPoint breakpoint list
    // (NodeDescriptor::curvePoints below), user-editable via
    // ui/src/nodes/CurveLfoEditor.tsx's canvas.
    CurveLfo,

    FeedbackDelay,       // see §4.2
    PluginInstance,
    Input, Output,
    PianoRoll,           // M10: a looping MIDI pattern source — see PianoRollProcessor.h
    Sequencer,           // a fixed-pitch (C3) step gate sequencer — see SequencerProcessor.h
    Sampler,             // M10 polish: MIDI-triggered instrument — see SamplerProcessor.h
    Oscillator,          // MIDI-triggered polyphonic synth-tone source — see OscillatorProcessor.h
    Filter,              // M11 nodes: multi-mode resonant filter — see FilterProcessor.h
    Compressor,          // M11 nodes: see CompressorProcessor.h
    // The M11 tanh Saturation, removed. The slot stays so every later
    // kind keeps its saved int. Nothing registers it: an old save's node
    // is rewritten to NodeKind::Saturation on load, see
    // ProjectState::migrateRetiredSaturationNodes.
    RetiredSaturation,
    Chorus,              // M11 nodes: see ChorusProcessor.h
    Reverb,              // M11 nodes: see ReverbProcessor.h
    StereoUtility,       // M11 nodes: see StereoUtilityProcessor.h

    // An "advanced" dB meter — L/R peak + RMS + true-peak gauges, dB
    // graduation, and a five-view tab row (Level, Spectrum, Loudness,
    // Stereo, Scope — see
    // ui/src/nodes/meterShared.tsx/MeterNode.tsx and the removed spec 2026-08-30-meter-node-views-design (git history)). Still audio in == audio out,
    // bit for bit — a spy, never a transform — but its live processor is now
    // a dedicated MeterProcessor (Source/Nodes/MeterProcessor.h,
    // NodeKindTraits::createProcessor) that owns its own peak/RMS/true-
    // peak/clip analysis rather than reading the edge tap feeding its input,
    // which is what Phase 1 did (PassthroughProcessor, reused from node
    // grouping's GroupInput/GroupOutput). Only the Level view actually
    // renders past Phase 2; the other six are frontend stubs until their
    // own analysis units (Phase 3/4) land.
    Meter,

    // Node grouping: a Group is a pure metadata/organizational shell (no
    // live processor of its own, see NodeKindTraits::createProcessor) —
    // its declared ports are a live mirror of whatever its GroupInput/
    // GroupOutput children currently declare (see ProjectController::
    // addGroupPort/removeGroupPort). GroupInput/GroupOutput are real live
    // nodes (PassthroughProcessor) that live *inside* a Group (their own
    // parentGroupId points at it) — exactly one of each per group, holding
    // a user-growable list of named/typed ports. All group boundary
    // traffic passes through these two; GraphModel::wireLiveConnection
    // redirects any edge landing on the Group's own mirrored port straight
    // through to the matching child's real port — see its own comment.
    Group, GroupInput, GroupOutput,

    // A MIDI source switcher: several self-growing Midi-In ports, one
    // Midi-Out port, only ever passing through whichever one input is
    // currently "active," switched on a musical grid boundary (Manual
    // click-to-queue, an authored Rotation step list, or weighted Random —
    // see MidiSwitchMode below). The first node needing more than one
    // *simultaneous, distinguishable* live MIDI input — AudioProcessorGraph
    // only gives every node one MIDI pin natively (see GraphModel::
    // wireLiveConnection's own comment), so this NodeKind is backed by
    // several real graph nodes under one descriptor, the same "one logical
    // node, several live AudioProcessorGraph nodes sharing state" shape
    // FeedbackDelay already established — see MidiSwitchProcessor.h and
    // GraphModel::addLiveMidiSwitchNode.
    MidiSwitch,

    // A free-running/tempo-synced noise modulation source — see
    // NoiseModulatorProcessor.h. Structurally identical to Lfo (one Control
    // Out port, wired into ModulationRouter the same way, plus the same
    // real "Retrigger" MIDI input port), just replacing Lfo's periodic
    // waveform set with a juce::Random-driven free-running noise generator
    // and a tempo-synced sample & hold mode, kept as its own NodeKind rather
    // than folded into Lfo's own Waveform enum so it's a separately
    // palette-addable, separately named node.
    NoiseModulator,

    // MIDI-in, MIDI-out: shifts every incoming note's pitch by a fixed
    // number of semitones (a single plain knob, see MidiTransposeProcessor.h)
    // before passing it through. Structurally the same "single ordinary
    // AudioProcessor, no multi-graph-node sharing" shape as ScaleFit just
    // below, and shares its exact stuck-note-safety mechanism.
    MidiTranspose,

    // MIDI-in, MIDI-out: quantizes/snaps every incoming note's pitch to a
    // musical scale (Root + Scale type, both ordinary stepped params — see
    // ProjectController::buildDescriptor's NodeKind::ScaleFit case) before
    // passing it through — see ScaleFitProcessor.h. Unlike MidiSwitch, this
    // needs only one MIDI in and one MIDI out and no *simultaneous*
    // distinguishable inputs, so it's a single ordinary AudioProcessor, not
    // a multi-graph-node-backed kind.
    ScaleFit,

    // A bank of 1..16 plain user-driven control knobs, each with its own
    // Control Out port — see MacroProcessor.h. No inputs of any kind (not
    // even Lfo/NoiseModulator's "Retrigger" MIDI port): its only source of
    // change is the user dragging a knob. The first node to actually use
    // ModulationRouter's (NodeId, PortId)-keyed source cells for more than
    // one port at once, and the first whose knobs are user-*renameable*
    // (ParamDescriptor::name, via ProjectController::renameMacroKnob) rather
    // than fixed at buildDescriptor time. Knobs grow/shrink explicitly via
    // ProjectController::addMacroKnob/removeMacroKnob rather than
    // auto-growing on wiring the way Mixer/MidiSwitch inputs do — this
    // node's knobs are its whole content, so adding one is a deliberate
    // action, not a side effect of connecting something.
    Macro,

    // An Ableton-Delay-style stereo delay — see DelayProcessor.h. Not to be
    // confused with FeedbackDelay above: that one is a bare one-block-
    // latency utility meant to sit inside a graph-level feedback *cycle*
    // (hence its Tap/Capture split — AudioProcessorGraph can't render a real
    // cycle). This is a self-contained effect with its own internal delay
    // line(s) and internal feedback loop, no graph-level cycle involved at
    // all, so it needs none of that machinery — a single ordinary
    // AudioProcessor, same shape as Filter/Compressor/Reverb.
    Delay,

    // A 3-band frequency splitter: Audio In -> Low/Mid/High Audio Out, each
    // its own stereo bus — see BandSplitterProcessor.h. The first node in
    // this codebase with more than one audio OUTPUT bus (Compressor's
    // Sidechain precedent is multi-INPUT); GraphModel::audioChannelRangeForPort
    // already handles this generically, no changes needed there. Low/Mid
    // Freq are the two crossover points; Slope is a shared crossover-slope-
    // steepness knob; Low/Mid/High Gain are independent per-band output
    // gains, in dB.
    BandSplitter,

    // A "capture this signal path to a WAV file" utility node — see
    // RecorderProcessor.h. Stereo Audio In -> Audio Out (a passthrough tap,
    // not a sink — other nodes may still be chained after it), Arm/Monitor/
    // Input Gain/Bit Depth params, and a real background juce::
    // AudioFormatWriter::ThreadedWriter + juce::TimeSliceThread doing the
    // actual disk write off the audio thread. The first node kind that
    // touches a filesystem from anywhere near the audio path — see that
    // file's own DESIGN NOTEs for how the lock-free hand-off keeps
    // processBlock() itself allocation/lock-free per §2.3. Recording is
    // driven by the shared TransportState (starts the instant transport
    // plays while armed, stops when it stops or Arm is turned off), not by
    // its own separate transport concept.
    Recorder,

    // A multitrack sample arrangement node — a small track-view arranger
    // living inside one graph node, edited through a modal overlay (same
    // interaction shape as PianoRoll's own — see AudioLoopEditor.tsx). Each
    // track holds an arbitrary number of sample clips placed on a shared
    // beat timeline (NodeDescriptor::audioLoopTracks); one MIDI In (always
    // present, ignored in Global trigger mode), one stereo "Audio Out"
    // master mixdown bus, plus one stereo Audio Out bus per track, added/
    // removed live via real AudioProcessor::addBus()/removeBus() calls — the
    // first node in this codebase to touch that API on a live instance; see
    // AudioLoopProcessor.h's own "dynamic buses" DESIGN NOTE and
    // GraphModel::addAudioLoopTrack/removeAudioLoopTrack for why a JUCE bus
    // here carries no identity beyond its position (removeBus() always
    // drops the trailing bus — there is no arbitrary-index removal — so
    // track identity is array order in NodeDescriptor::audioLoopTracks/
    // ports, exactly the same "identity = declaration order" precedent
    // Mixer's own inputs already establish for audioChannelRangeForPort).
    //
    // Loop Mode (Loop / One-Shot, loopModeParamId) and Trigger Mode
    // (Global / Trigger / Hold, triggerModeParamId) are independent axes,
    // both ordinary stepped ParamDescriptors — the same "plain scalar
    // choice the generic setParam/ParamKnob machinery already handles"
    // precedent MidiSwitch's own mode/gridDivision params establish (see
    // this enum's own MidiSwitch comment above) — not bespoke
    // NodeDescriptor fields. See AudioLoopProcessor.h's own class comment
    // for the full six-combination playback model.
    AudioLoop,

    // An audio source switcher — MidiSwitch's exact Manual/Rotation/Random/
    // Trigger switching model (same mode enum shape, same grid-boundary/
    // manual-queue/Trigger-In-Note-On mechanics), but crossfading between
    // audio signals instead of passing through one MIDI stream. Unlike
    // MidiSwitch, this is a SINGLE ordinary AudioProcessor, not a multi-
    // graph-node/shared_ptr-state cluster: MidiSwitch only needed that
    // shape because AudioProcessorGraph gives every node exactly one MIDI
    // pin (see this enum's own MidiSwitch comment above), a constraint
    // audio ports never had — GraphModel::audioChannelRangeForPort already
    // lets one processor expose several simultaneous audio ports as
    // channel-range slices of one bus (see its own NodeKind::AudioSwitch
    // branch), the same mechanism Mixer's own stereo inputs already use.
    // This node's one real MIDI port (Trigger In) fits AudioProcessorGraph's
    // native one-pin-per-node model directly, so none of MidiSwitch's
    // MidiSwitchInputProcessor/triple-buffer-exchange/ordering-connection
    // machinery is needed either. See AudioSwitchProcessor.h.
    AudioSwitch,

    // MIDI-in, MIDI-out: a pure passthrough tap (structurally the same
    // "single ordinary AudioProcessor" shape as MidiTranspose/ScaleFit
    // above) that, while armed and the shared TransportState is playing,
    // captures whatever MIDI passes through it into an editable
    // PianoRoll-style pattern (NodeDescriptor::midiNotes/patternLengthBeats)
    // — see MidiRecorderProcessor.h. Deliberately NOT a looper: MIDI Out is
    // always the unmodified passthrough signal, even after a take is
    // captured; the pattern is a static "freeze" of an upstream chain,
    // reused elsewhere (e.g. a PianoRoll node) rather than played back by
    // this node itself. Shares Recorder's arm + TransportState-driven
    // lifecycle (armed is a side-effect-free atomic flip in setParamValue;
    // real side effects live only in ProjectController's
    // prepareArmedMidiRecorderTakes/finalizeMidiRecorderTakes, called at the
    // same 3 call sites Recorder uses), but capture flows message-thread-
    // ward (audio thread produces, message thread drains via a publish-by-
    // count hand-off, RecorderProcessor's live-waveform-bucket pattern) —
    // the opposite direction from PianoRoll/Sequencer's triple buffer, so
    // that mechanism doesn't apply here. Take history
    // (MidiRecorderProcessor::takeHistory) is session-only, same rationale
    // as Recorder's own take history.
    MidiRecorder,

    // A bank of 1..16 user-named momentary buttons - see
    // the removed spec 2026-08-18-button-macro-node-design (git history) and
    // ButtonMacroButtonProcessor.h. Sibling of Macro above (renamed "Knob
    // Macro" in the UI only - no change to that NodeKind or its own
    // identifiers), but a button's live state is a momentary press/release
    // gesture, not a draggable value, so it deliberately bypasses the
    // param/undo system entirely (see the design doc's "Why button press
    // bypasses the param system") - a button's identity (id + user-given
    // name) lives in NodeDescriptor::buttonMacroButtons below instead of a
    // ParamDescriptor. Each button has its own Control Out (a 0/1 gate) AND
    // its own Midi Out (a fixed Note On/Off on press/release) - two real
    // graph pins AudioProcessorGraph can't both fit on one MIDI-output-pin-
    // per-node graph node, so (like MidiSwitch above) this NodeKind is
    // backed by several real live graph nodes under one descriptor, one
    // ButtonMacroButtonProcessor per button - simpler than MidiSwitch's own
    // multi-node shape though: every button's Control Out/Midi Out are
    // independent of every other's, always, so there is no shared state, no
    // arbiter, and no ordering connection needed between them the way
    // MidiSwitch's inputs-plus-output-processor cluster needs. Appended
    // last, after MidiRecorder - ProjectState.cpp persists a node's kind as
    // a raw static_cast<int>, not a string, so a new member MUST be
    // appended here, never inserted, or every existing saved project's
    // node-kind ints silently reinterpret as the wrong kind on load.
    ButtonMacro,

    // Stereo in -> independent Left/Right mono outs — see
    // StereoSplitterProcessor.h. Pure channel routing, no params. The mono
    // output buses follow the same "declaration order decides the live
    // channel range, GraphModel needs no changes" precedent BandSplitter's
    // own comment documents. Appended last, after ButtonMacro — see this
    // enum's own comment on ButtonMacro for why a new member must never be
    // inserted.
    StereoSplitter,

    // Independent Left/Right mono ins -> one stereo out — see
    // StereoMergerProcessor.h. The mirror image of StereoSplitter; pure
    // channel routing, no params.
    StereoMerger,

    // A hardware MIDI controller source — no inputs of any kind, one "MIDI
    // Out" port, forwarding every message from a user-selected juce::MidiInput
    // device unchanged. See PianoInputProcessor.h. Deliberately independent
    // of Settings > MIDI / MidiControllerHub (that global input exists only
    // for MIDI Learn capture): this node opens its own juce::MidiInput, so
    // two Piano Input nodes may select the same device or different ones, and
    // either may share a device Settings also has open. Appended last, after
    // StereoMerger — see this enum's own comment on ButtonMacro for why a new
    // member must never be inserted (ProjectState.cpp persists a node's kind
    // as a raw static_cast<int>).
    PianoInput,

    // Two stereo Audio Ins -> one stereo Audio Out, one "Balance" knob
    // [-1, 1] — an equal-power crossfader (constant perceived loudness
    // through the sweep, g1^2 + g2^2 == 1), NOT a linear balance like Pan.
    // A single ordinary AudioProcessor (see FadeProcessor.h); the two
    // stereo input buses follow the same "declaration order decides the
    // live channel range, GraphModel needs no changes" precedent
    // StereoMerger's own comment documents. Appended last, after PianoInput
    // — see this enum's own comment on ButtonMacro for why a new member
    // must never be inserted.
    Fade,

    // A canvas annotation — user-typed text in a resizable, colored box.
    // No ports of any kind, no params, and no live processor at all (see
    // NodeKindTraits::createProcessor): it exists purely to document a
    // patch for a human reader. Structurally the lightest kind in this
    // codebase — lighter than NodeKind::Group, which at least mirrors its
    // children's ports. Its whole content lives in the NodeDescriptor
    // noteText/noteFontSize/noteColor/noteWidth/noteHeight fields below
    // rather than in ParamDescriptors: none of it is a numeric value the
    // generic setParam/ParamKnob machinery could carry, the same reasoning
    // NodeKind::ButtonMacro's own buttonMacroButtons list already uses.
    // Because it declares no ports it can never be wired, can never appear
    // in a cycle, and is never touched by the Tarjan check,
    // LevelTapProcessor, or ModulationRouter. Appended last, after Fade —
    // see this enum's own comment on ButtonMacro for why a new member must
    // never be inserted.
    Note,

    // Resampler node design (the removed spec 2026-09-01-resampler-node-design (git history)): a feedback-safe "capture this chain's own output,
    // play it back as a one-shot" node — one stereo Audio In, one MIDI
    // Trigger In, one stereo Audio Out. Backed by two real
    // AudioProcessorGraph nodes sharing state (see ResamplerProcessor.h
    // and GraphModel::addLiveResamplerNode), the same structural shape
    // FeedbackDelay uses and for the same reason: neither half's audio
    // output depends on the other's audio input, so a real feedback loop
    // through this node stays genuinely acyclic at the AudioProcessorGraph
    // level — see nodeKindBreaksFeedbackCycle() above. Appended last, after
    // Note — see this enum's own comment on ButtonMacro for why a new
    // member must never be inserted.
    Resampler,

    // Stereo in -> stereo out, 8-band parametric EQ: every band has On/Type/
    // Freq/Gain/Q/Slope as ordinary params, plus a node-level Output Gain -
    // see ParametricEqProcessor.h. A single ordinary AudioProcessor, same
    // shape as Filter. Appended last, after Resampler - see this enum's own
    // comment on ButtonMacro for why a new member must never be inserted.
    ParametricEq,

    // MIDI-in, MIDI-out arpeggiator: held notes in, one note per step out
    // (Mode/Rate/Feel/Octaves/Gate/Swing/Latch) - see ArpeggiatorProcessor.h.
    // A single ordinary AudioProcessor, same shape as ScaleFit. Steps lock
    // to the transport while it plays and free-run at tempo while stopped.
    // Appended last, after ParametricEq - see this enum's own comment on
    // ButtonMacro for why a new member must never be inserted.
    Arpeggiator,

    // Control-in, Control-out math: 2..8 inputs combined by one Op (Add,
    // Multiply, Min, Max, Sample & Hold, ...) then Scale/Offset - see
    // MathProcessor.h. Each input is a param whose Control In port exists
    // from creation. Appended last, after Arpeggiator - see this enum's own
    // comment on ButtonMacro for why a new member must never be inserted.
    Math,

    // Granular synth: grains read from a loaded sample or a live ring fed by
    // its Audio In, played by MIDI voices or a Drone voice - see
    // GranularProcessor.h. Holds a samplePath exactly like Sampler (see
    // nodeKindHoldsSample below). Appended last, after Math - see this
    // enum's own comment on ButtonMacro for why a new member must never be
    // inserted.
    Granular,

    // Lookahead brickwall limiter: Input Gain, Ceiling, Release and a
    // stepped 0..10 ms Lookahead that sets the node's reported latency - see
    // LimiterProcessor.h. Appended last, after Granular.
    Limiter,

    // Noise gate / downward expander (Mode select) with an always-present
    // Sidechain input like Compressor's - see GateProcessor.h. Appended
    // last, after Limiter.
    Gate,

    // Monophonic pitch tracker: Audio In analysed by YIN, MIDI Out one note
    // at a time (Range Low/High, Threshold, Confidence, Min Length) - see
    // PitchTrackerProcessor.h. No audio output. Appended last, after Gate.
    PitchTracker,

    // Tunnel: a cable-free link between two points of the graph. Every
    // Tunnel In and Tunnel Out naming the same NodeDescriptor::tunnelChannel
    // is linked. The channel carries one signal kind (Audio, MIDI or
    // Control), held as each tunnel's single port's own kind, kept equal
    // across the whole channel by ProjectController::setTunnelKind. Several
    // Ins on one channel sum (audio), merge (MIDI) or add (Control), and
    // several Outs each receive the whole signal. Both are live
    // PassthroughProcessor nodes. Audio/MIDI links are real hidden graph
    // connections In -> Out (GraphModel::syncTunnelLinks), so a tunnel adds
    // zero latency and goes through the same cycle check a cable does. A
    // Control link is never a graph connection: republishModulationRoutes
    // chases a Tunnel Out back to whatever feeds the channel's Ins, the
    // same chase-through a Group's Control boundary port already uses.
    // Appended last, after PitchTracker.
    TunnelIn,
    TunnelOut,

    // Multi-mode saturation: two shaper modes morphed together inside an
    // oversampled loop with feedback, a clean low band, envelope-driven
    // drive and a drawn Custom transfer curve (NodeDescriptor::curvePoints,
    // shared with CurveLfo). See SaturationProcessor.h. Named Distortion
    // until it replaced the old tanh Saturation (RetiredSaturation above).
    // Appended last, after TunnelOut.
    Saturation,

    // MIDI-in, MIDI-out: reshapes every Note On's velocity (Scale, Offset,
    // then Min/Max clamp) before passing it through. The velocity
    // counterpart of MidiTranspose, same single-processor shape. See
    // MidiVelocityProcessor.h. Appended last, after Saturation.
    MidiVelocity,

    // Internal clock pulse generator: one Note On/Off per pulse on its MIDI
    // Out, synced to the beat grid or every N ms, restarted by a Note On on
    // its Reset input. Graph-internal only, no hardware clock. See
    // MidiClockProcessor.h. Appended last, after MidiVelocity.
    MidiClock,

    // Envelope follower: Audio In analysed, Mod Out publishes its smoothed
    // level (Peak or RMS, Attack/Release, Gain, Floor) as unipolar [0, 1]
    // Control. No audio output. See EnvelopeFollowerProcessor.h. Appended
    // last, after MidiClock.
    EnvelopeFollower,

    // Hardware input: one stereo Audio Out carrying the chosen channels of
    // the Settings audio input device, with a dB Gain and a meter. See
    // HardwareInputProcessor.h, and its DESIGN NOTE for why this is not
    // NodeKind::Input. Appended last, after EnvelopeFollower.
    HardwareInput,

    // Swept allpass phaser and modulated-delay flanger, stereo Audio In ->
    // Audio Out, free or tempo-synced sweep (shared ModFxLfo). See
    // PhaserProcessor.h and FlangerProcessor.h. Appended last, after
    // HardwareInput.
    Phaser,
    Flanger,

    // 16-pad drum sampler: MIDI In, a stereo mix out, and one stereo port
    // per pad switched to Output = Port. See DrumKitProcessor.h. Appended
    // last, after Flanger.
    DrumKit,

    // 16-lane step pattern on notes 36..51, a pure MIDI generator with the
    // Sequencer's Trigger and One-Shot. See DrumPatternProcessor.h. Appended
    // last, after DrumKit.
    DrumPattern,

    // Hardware MIDI destination: one MIDI In, sent to an OS MIDI output
    // device picked on the node, with a Channel override, optional MIDI
    // beat clock and a panic on stop. The mirror of PianoInput. See
    // MidiOutputProcessor.h. Appended last, after DrumPattern.
    MidiOutput,

    // One MIDI In, 2..8 MIDI Outs. Each note goes to the output its Mode
    // picks: by key split, velocity split, channel, or round-robin. Several
    // live graph nodes under one descriptor, see MidiSplitterProcessor.h.
    // Appended last, after MidiOutput.
    MidiSplitter,

    // MIDI In, five Control Outs: Pitch (Low..High Note), Velocity, one CC,
    // Aftertouch (unipolar) and Bend (bipolar). Last-note priority, values
    // hold after Note Off, shared Smooth slew. See MidiToControlProcessor.h.
    // Appended last, after MidiSplitter.
    MidiToControl,

    // One stereo loop with overdub, single-level undo/redo and Free or
    // bar-synced takes. Audio In, MIDI Trigger In, Audio Out. The loop is
    // not saved with the project. See LooperProcessor.h. Appended last,
    // after MidiToControl.
    Looper,

    // Channel vocoder: Carrier In (or a built-in Saw/Noise carrier) shaped
    // by the band envelopes of the Modulator input, with Formant shift,
    // Sibilance pass-through and Freeze. See VocoderProcessor.h. Appended
    // last, after Looper.
    Vocoder,

    // Stereo Audio In -> Audio Out pitch shift by Semitones plus Fine,
    // timing unchanged. Live mode is a two-tap delay line with no reported
    // latency, HQ mode a streaming phase vocoder reporting fftSize. See
    // PitchShifterProcessor.h. Appended last, after Vocoder.
    PitchShifter,

    // UI name "Mod Clips". AudioSwitch's switching model over 1 to 8
    // Control inputs, one Control Out and the same Trigger In, gliding
    // linearly between inputs over the Glide param. The same
    // AudioSwitchProcessor in its Control signal mode, sharing AudioSwitch's
    // descriptor fields, GraphModel/ProjectController/bridge calls and
    // persistence (nodeKindUsesAudioSwitchEngine). Appended last, after
    // PitchShifter.
    ModSwitch
};

// Number of NodeKind values. Keep in step with the enum's last entry.
// Sizes the node-kind registry (Source/Nodes/NodeKindTraits.h).
inline constexpr int nodeKindCount = static_cast<int> (NodeKind::ModSwitch) + 1;

// Meter and Output display params (ids kMeterScaleParamId up to
// kMeterLastParamId) are view state: saved with the project, never an undo
// step. A tab click or a Scale change must not bury the user's real edits
// under undo entries. Same contract as the piano roll scroll.
[[nodiscard]] inline constexpr bool isViewStateParam (NodeKind kind, uint32_t paramId) noexcept
{
    return (kind == NodeKind::Meter || kind == NodeKind::Output)
        && paramId >= kMeterScaleParamId && paramId <= kMeterLastParamId;
}

// DESIGN NOTE: ModSwitch is not a third switch implementation. It runs on
// AudioSwitchProcessor (Signal::Control), so every AudioSwitch-named path
// (setAudioSwitchState, queueAudioSwitchInput, add/removeAudioSwitchInput,
// the audioSwitch* descriptor fields, the audio-switch-update push) serves
// both kinds. Check with this, never `kind == NodeKind::AudioSwitch`, where
// the switch engine is meant.
[[nodiscard]] inline bool nodeKindUsesAudioSwitchEngine (NodeKind kind) noexcept
{
    return kind == NodeKind::AudioSwitch || kind == NodeKind::ModSwitch;
}

[[nodiscard]] inline bool nodeKindIsTunnel (NodeKind kind) noexcept
{
    return kind == NodeKind::TunnelIn || kind == NodeKind::TunnelOut;
}

// A tunnel's one port gets a fixed id per signal kind, so retyping a
// channel gives the port a new id and every cable on the old kind is
// dropped by GraphModel::setNodePorts' ordinary orphan cleanup.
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

// The one port a Tunnel In (an input) or Tunnel Out (an output) carries
// for signal kind `kind`. Shared by ProjectController::buildDescriptor and
// GraphModel::setTunnel so a retype builds exactly what creation does.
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

// See PortDescriptor::controlRangeMin/Max's own comment. The native output
// range a Control-Out-port-owning node's live processor actually publishes.
//
// Macro range unification pass: every current Control source (Lfo,
// NoiseModulator, Macro) now publishes bipolar [-1, 1] uniformly — Macro's
// knobs were originally unipolar [0, 1] (a deliberate, then-confirmed scope
// choice), but that made Macro the one source with different modulation
// math than everything else, and a real bug (Macro run through code that
// assumed every source was [-1, 1] — see MacroProcessor.h's own DESIGN
// NOTE) is exactly what motivated this unification: one constant rule for
// every modulation source, requested directly by the user. This makes the
// function's own `kind` parameter currently unused (kept, unnamed, rather
// than dropped) — the NodeKind-keyed shape is retained on purpose so a
// future source publishing a genuinely different native range doesn't need
// this mechanism, or any of its call sites, reinvented; it only needs this
// one function's body to branch again.
//
// A free inline function here, not a private helper duplicated per call
// site or a bare literal, for the same reason isLogarithmicParamName is
// one: ProjectController::buildDescriptor/GraphModel::addMacroKnob
// (setting it at construction) and ProjectState (recomputing it fresh on
// every project load rather than persisting a second, potentially-stale
// copy into the project XML) can't drift from each other.
//
// NodeKind::Envelope pass: the first real branch this function's `kind`
// parameter has ever needed, exactly the case its own comment above was
// kept unnamed-but-present for. An envelope's REST state must mean
// genuine "no modulation," not a bipolar source sitting at its own signed
// midpoint the way Lfo/NoiseModulator/Macro's [-1, 1] does — and that's
// not just a labeling nicety: ModulationRouter::applyUnipolar's own
// comment establishes that the DEFAULT (Edge::unipolar == false) delivery
// path uses a source's raw sample completely unremapped, with no reference
// to its declared range at all. Publishing Envelope's real, native [0, 1]
// shape (idle == 0, peak == 1) rather than forcing it through the same
// *2-1 remap every other source uses means: left at the default bipolar
// edge setting, idle genuinely adds zero delta (correct), and ticking
// Edge::unipolar (the existing, already-understood "only ever push the
// target upward from base" toggle) is what a user reaches for to get full-
// depth "envelope opens the target upward from its base value" behaviour —
// no new UI concept needed, just this function actually telling the truth
// about what EnvelopeProcessor.h's Mod Out really publishes.
// Button Macro pass: a button's Control Out is a momentary GATE, not a
// signed offset - idle (not held) must mean genuine "no modulation," the
// exact same reasoning NodeKind::Envelope's own branch above already
// documents for its idle/rest state. Sharing Envelope's native [0, 1] shape
// gets a button the same free behaviour Envelope's own comment describes:
// left at the default bipolar edge setting, an unpressed button adds zero
// delta (correct), and ticking Edge::unipolar is what reaches full-depth
// "button press pushes the target upward from base."
// Defined in Source/Nodes/NodeKindTraits.h, read from the kind's
// registry entry (NodeKindTraits::controlRange).

// Whether one port opts into summing a wider source down into its own
// channel count instead of truncating it - PortDescriptor::sumsWiderSources
// (see that field's own comment for what the flag actually does and why it
// is an explicit opt-in rather than something inferred from `channels == 1`).
//
// A free function next to controlSourceRange() just above, for exactly the
// reason that one exists: this fact is DERIVED from the owning node's kind
// plus the port's own id, and two independent places need it - ProjectController::
// buildDescriptor, when a node is first created, and ProjectState::loadInto,
// which rebuilds every descriptor from the ValueTree on every project load,
// undo and redo. Encoding it separately in both is a second source of truth
// with a silent failure mode: a future second opt-in port added only to
// buildDescriptor would work for the rest of the session and then quietly
// revert to false the first time the project was reloaded or undone.
//
// Currently true only for Oscillator's mono "FM In" (port id 3), the one
// port with an actual approved "sum L+R" decision behind it (the removed spec 2026-08-24-oscillator-fm-design (git history)). No PortKind/PortDirection
// argument: an Oscillator's port id 3 IS that audio input by construction
// (ProjectController::buildDescriptor's NodeKind::Oscillator case is the
// only thing that ever mints an Oscillator's ports), so the kind+id pair
// already identifies it uniquely.
// Defined in Source/Nodes/NodeKindTraits.h, read from the kind's
// registry entry (NodeKindTraits::sumsWiderSourcesPort).

// Resampler node design: which NodeKind is allowed to sit inside a graph
// cycle without GraphModel::wouldCreateInvalidCycle/
// rejectIllegalCyclesAfterBatchRestore rejecting it. Originally an inline
// `kind == NodeKind::FeedbackDelay` comparison, repeated at three call
// sites in GraphModel.cpp — factored out here, the same "one place to
// change, one place the reason is documented" precedent isLogarithmicParamName/
// controlSourceRange/portSumsWiderSources above already establish, once a
// second kind (Resampler) needed to qualify too.
//
// A kind qualifies here because its live audio inputs and outputs sit on
// two separate, graph-level-unconnected AudioProcessorGraph nodes — see
// FeedbackDelayProcessor.h's class comment for why a real cycle can only
// ever render correctly through that split, never through a single node
// wired directly into its own feedback path. NodeKind::Resampler qualifies
// for the identical structural reason (see ResamplerProcessor.h): its
// capture half (audio in, no audio out) and playback half (audio out, no
// audio in) are two more such nodes.
// Defined in Source/Nodes/NodeKindTraits.h, read from the kind's
// registry entry (NodeKindTraits::breaksFeedbackCycle).

// Which kinds own NodeDescriptor::samplePath/sampleFileName: one audio file,
// loaded by ProjectController::loadSample, persisted as its path only and
// re-decoded on load/undo/duplicate/preset. Sampler first; Granular reuses
// the whole path rather than growing a second copy of it.
// Defined in Source/Nodes/NodeKindTraits.h, read from the kind's
// registry entry (NodeKindTraits::holdsSample).

// MidiSwitch: which mechanism currently decides the next input. Manual
// click-to-queue (GraphModel::queueMidiSwitchInput) always works regardless
// of mode and lands on the next Quantize (Grid param) boundary.
//
// Sequence plays the authored step list (MidiSwitchRotationStep) on the
// song's own timeline: the list is anchored at bar 1 (ppq 0) and loops, so
// the step in effect is a pure function of the playhead position, and each
// step lasts its own free lengthBeats (sixteenth granularity), switching at
// its exact position rather than on a Quantize boundary. A manual pick (an
// input or Stop) in Sequence mode puts the node "live": it stops following
// the sequence until switchResumeSequencePortId is queued, which hands
// control back at the next Quantize boundary, to whatever step the song
// position is in by then. Leaving Sequence mode, or an arrangement Auto
// segment, ends live too.
//
// DESIGN NOTE: this mode was "Rotation": steps lasted whole Grid units and
// advanced by counting Grid crossings from wherever the sequence last
// restarted (Play, an edit, an Auto segment). The enumerator value (1) and
// the persisted/bridged "rotation" field names are unchanged, so projects
// and automation keep their meaning; only the timing model changed.
//
// Trigger still resolves ON the grid, same as Manual and Random: a real MIDI
// Note On arriving on the node's own dedicated "Trigger In" port
// (MidiSwitchOutputProcessor::triggerInPortId) only ARMS the next step,
// exactly like a manual click-to-queue does; the actual switch lands at the
// next grid boundary, not at the Note On's own sample offset. (An earlier
// version advanced immediately, ignoring the grid entirely — reported as a
// bug: it made Trigger mode feel disconnected from the rest of the
// arrangement, since the switch could land anywhere inside a bar instead of
// on a beat.) Several Note Ons landing before the next boundary compound —
// each arms one further step past whatever's already armed — so by the time
// the boundary lands, the sequence has advanced as many steps as there were
// triggers. It reuses the exact same authored step list as Sequence
// (MidiSwitchRotationStep — see NodeDescriptor::midiSwitchRotation), just
// deciding how far to advance from an external signal instead of the song
// position; `lengthBeats` is simply unused in Trigger mode.
enum class MidiSwitchMode { Manual, Sequence, Random, Trigger };

// The "Stop" pick on a MidiSwitch/AudioSwitch node (shown to the user as
// MIDI Clips/Audio Clips). Queued through the same manual-queue path a real
// input click uses (queueMidiSwitchInput/queueAudioSwitchInput), so it lands
// exactly when an input click would: the next grid boundary, or at once in
// Trigger mode. Once it lands the node passes nothing and its Mode logic
// stays paused (no Sequence step, Random pick or Trigger In advance) until a
// real input is picked again; transport Stop/Play keeps it stopped. An
// arrangement lane segment entry still takes over. Never a real port id;
// also reported back as the pending input while queued. Mirrored by
// ui/src/nodes/midiSwitchShared.ts's SWITCH_STOP_PORT_ID.
inline constexpr PortId switchStopPortId = 0xFFFF;

// Sequence mode's "follow the sequence again" pick: queued through the same
// manual-queue path, it ends live mode (see MidiSwitchMode) at the next
// Quantize boundary, also clearing a Stop pick. Ignored in the other modes.
// Never a real port id; reported back as the pending input while queued.
// Mirrored by ui/src/nodes/midiSwitchShared.ts's SWITCH_RESUME_PORT_ID.
inline constexpr PortId switchResumeSequencePortId = 0xFFFE;

// A Sequence step's length: free, at sixteenth-note granularity, at least one
// sixteenth. The one place a step length is clamped and snapped, shared by the
// bridge, persistence and both processors.
inline constexpr double minSequenceStepBeats = 0.25;
inline constexpr double maxSequenceStepBeats = 1024.0;
[[nodiscard]] inline double snapSequenceStepBeats (double beats) noexcept
{
    if (! (beats > 0.0))
        return minSequenceStepBeats;
    const double sixteenths = std::round (beats / minSequenceStepBeats);
    return std::clamp (sixteenths * minSequenceStepBeats, minSequenceStepBeats, maxSequenceStepBeats);
}

// True for a MidiSwitch/AudioSwitch input still carrying its default
// positional name ("MIDI In 3", "Audio In 1"), false once the user renamed
// it (ProjectController::renameSwitchInput). Input removal renumbers only
// default names, so a user's name survives a neighbour's removal.
// `prefix` includes the trailing space, e.g. "MIDI In ".
[[nodiscard]] inline bool isDefaultSwitchInputName (const juce::String& name, const juce::String& prefix)
{
    if (! name.startsWith (prefix))
        return false;
    const auto rest = name.substring (prefix.length());
    return rest.isNotEmpty() && rest.containsOnly ("0123456789");
}

// One entry in a MidiSwitch node's authored Sequence (or Trigger) step list:
// play `inputPort` for `lengthBeats` (snapSequenceStepBeats), then the next
// step, looping back to the first once the list is exhausted. In Trigger
// mode `lengthBeats` is ignored — the step advances on the next Trigger In
// Note On instead of after any fixed length. Saved before free lengths as
// `lengthBars` Grid units, converted on load (loadSwitchSchedule).
struct MidiSwitchRotationStep
{
    PortId inputPort = 0;
    double lengthBeats = 4.0;
};

// One input's relative pick probability in Random mode — a plain weight,
// not a fraction (MidiSwitchOutputProcessor normalizes across whatever
// inputs currently exist), so removing/adding inputs never requires
// renormalizing everything else.
struct MidiSwitchInputWeight
{
    PortId inputPort = 0;
    float weight = 1.0f;
};

// AudioSwitch's exact analogue of MidiSwitchMode above — same four values,
// same manual-queue/Sequence/Random/Trigger semantics,
// just switching which audio input crossfades to the front instead of
// which MIDI stream passes through. A distinct enum rather than reusing
// MidiSwitchMode so AudioSwitch's own bridge/persistence signatures stay
// self-contained and don't read as MIDI-specific.
enum class AudioSwitchMode { Manual, Sequence, Random, Trigger };

// AudioSwitch's analogue of MidiSwitchRotationStep — same shape, same
// song-anchored looping-sequence semantics (lengthBeats unused in Trigger mode).
struct AudioSwitchRotationStep
{
    PortId inputPort = 0;
    double lengthBeats = 4.0;
};

// AudioSwitch's analogue of MidiSwitchInputWeight — same shape, same
// plain-weight/normalized-at-pick-time semantics.
struct AudioSwitchInputWeight
{
    PortId inputPort = 0;
    float weight = 1.0f;
};

// M10: one note in a PianoRoll node's pattern. Beats, not samples/seconds —
// resolved against TransportState's tempo at render time (PianoRollProcessor::
// processBlock), so changing the project tempo reflows every pattern's
// timing for free rather than needing every note re-authored.
struct MidiNoteDescriptor
{
    int pitch = 60;              // MIDI note number, middle C = 60
    double startBeat = 0.0;      // offset from the pattern's own start
    double lengthBeats = 0.25;   // a sixteenth note at 4/4 - see PianoRollNode.tsx's step-grid resolution
    float velocity = 1.0f;
    // Probability [0, 1] the note plays on a given pass. Only the Sequencer
    // reads it (SequencerProcessor's Chance DESIGN NOTE); every other
    // pattern kind ignores it. Persisted only when below 1.
    float chance = 1.0f;
    // Sequencer only, like chance (SequencerProcessor's groove DESIGN
    // NOTE). Hits per step, 1..4, and which passes the step plays on
    // (SequencerProcessor::Condition, 0 = always). Persisted only when not
    // the default, so older files and other pattern kinds are untouched.
    int ratchet = 1;
    int condition = 0;
    // Sequencer only (SequencerProcessor's beyond-MIDI DESIGN NOTE). link 1
    // ties the step legato into the next one. Persisted only when set.
    int link = 0;
    // Piano Roll v2: a stable identity for selection, drags and undo.
    // 0 means unassigned. Unique within one pattern only. Persisted only
    // when set; assignMissingNoteIds fills the gaps on load and edit.
    int id = 0;

    bool operator== (const MidiNoteDescriptor&) const = default;
};

// Piano Roll v2 phase 4 (D5 A): one extra lane under a Piano Roll's notes.
// A CC or pitch-bend lane is sent as MIDI on the node's MIDI out; a mod
// lane is a violet Control output port (portIdForPianoRollLane) any param
// can be driven from. Points use the pattern's beats and loop with it, and
// a value is [0, 1]: a CC's 0..127, pitch bend's full down..up, a mod
// lane's unipolar output. Tension bends the segment that starts at a
// point, AutomationCurve.h's shape.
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
    int id = 1;   // 1..maxPianoRollLanes, stable, unique within the node
    PianoRollLaneKind kind = PianoRollLaneKind::Cc;
    int cc = 1;   // Cc lanes only, 0..127
    std::vector<PianoRollLanePoint> points;   // sorted by beat
    bool operator== (const PianoRollLane&) const = default;
};

inline constexpr int maxPianoRollLanes = 8;
inline constexpr int maxPianoRollLanePoints = 512;

// A mod lane's Control Out port id. Far above the node's MIDI ports.
[[nodiscard]] inline constexpr PortId portIdForPianoRollLane (int laneId) noexcept { return (PortId) (100 + laneId); }

// Gives every note with id 0 a fresh id above the pattern's current
// maximum, in list order, and renumbers duplicates the same way. Pure,
// deterministic, so the UI's own fill (pianoRollShared.tsx's
// withNoteIds) lands on the same ids for the same list.
inline void assignMissingNoteIds (std::vector<MidiNoteDescriptor>& notes)
{
    int maxId = 0;
    for (const auto& n : notes)
        maxId = n.id > maxId ? n.id : maxId;

    // Sorted ids already kept, binary searched: a 4096-note pattern stays cheap.
    std::vector<int> seen;
    seen.reserve (notes.size());
    for (auto& n : notes)
    {
        auto at = std::lower_bound (seen.begin(), seen.end(), n.id);
        if (n.id <= 0 || (at != seen.end() && *at == n.id))
        {
            n.id = ++maxId;
            at = seen.end();   // maxId grows, so it always sorts last
        }
        seen.insert (at, n.id);
    }
}

// One user-drawn breakpoint of a NodeKind::CurveLfo node's waveform. `x` is
// this point's own position within the single cycle, [0, 1) - points are
// always kept sorted ascending by x, with no two points sharing an x. `y` is
// the waveform's value at that x, bipolar [-1, 1] (controlSourceRange()'s
// default, unchanged for this NodeKind). `curve` bends the SEGMENT running
// from this point to the next one (or, for the last point, the closing
// segment that wraps back to the first point one cycle later). It is the
// arrangement automation lanes' own tension, [-1, 1]: 0 is a straight line,
// positive moves early toward the next point's value, negative moves late.
// See CurveLfoProcessor.h's own "tension-bend shape" and "closing the loop"
// DESIGN NOTEs for the exact math (evaluateCurve(), also in that file) this
// drives — a single scalar handle per segment, deliberately chosen over
// free two-sided bezier handles because it can never fold the curve back on
// itself in x, a real requirement for a well-defined phase->value lookup.
// Oscillator's Custom waveform reuses this struct and the same math.
struct CurveLfoPoint
{
    float x = 0.0f;
    float y = 0.0f;
    float curve = 0.0f;

    bool operator== (const CurveLfoPoint&) const = default;
};

// Which algorithm makes an AudioLoopClipDescriptor's audio fill exactly
// `lengthBeats` at the project's current tempo, instead of playing at the
// source file's own native rate. Declared here rather than in
// AudioLoopProcessor.h, same "small mode enum shared between the descriptor
// layer and the processor that interprets it" precedent MidiSwitchMode
// above already establishes (AudioLoopProcessor.h includes this header and
// reuses this type directly, not a duplicate/plain-int mirror).
// Natural is the default and reproduces this node's entire pre-time-stretch
// behavior byte-for-byte — see AudioLoopProcessor.h's own "time-stretch"
// DESIGN NOTE for why the other three modes needed genuinely persistent
// per-clip DSP state, unlike everything else this node renders.
enum class StretchMode { Natural, Resample, Wsola, PhaseVocoder };

// One sample clip on a NodeKind::AudioLoop track. Beats, not samples/seconds
// — same tempo-reflows-for-free rationale MidiNoteDescriptor's own comment
// gives — except sourceOffsetSeconds, which is a trim point WITHIN the
// source file itself and has no timeline/tempo meaning of its own.
// startBeat/lengthBeats are a continuous double, not a grid index/cell, even
// though the overlay UI defaults to snapping — free placement (Shift-drag)
// needs that precision. Only the file *path* is persisted (mirrors
// Sampler's own samplePath precedent exactly); the decoded audio lives only
// in ProjectController's sample cache, reloaded from samplePath on undo/
// redo/project-load.
//
// lengthBeats means "the cut" uniformly across every stretchMode, not just
// Natural — how much of the source file (starting at sourceOffsetSeconds) is
// selected, and how much timeline width the clip occupies. It has no
// influence on the stretch RATIO. stretchBpm is what does: "the tempo this
// clip's cut is considered to natively represent." 0.0 is a sentinel for
// "unset / matches the project tempo" (bypass to Natural-identical output),
// not a real BPM value — a fresh clip starts at 0.0. AudioLoopProcessor::
// renderWindow() derives lengthRatio from stretchBpm vs. the live project
// bpm alone; see its own comment for the exact formula and why lengthBeats
// cancels out of it algebraically.
struct AudioLoopClipDescriptor
{
    juce::String samplePath;
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    double sourceOffsetSeconds = 0.0;
    StretchMode stretchMode = StretchMode::Natural;
    double stretchBpm = 0.0;   // 0.0 = unset, matches project tempo (bypass) — see struct comment above
    // True plays this clip's cut back to front. Resolved entirely at the
    // sample-cache layer (ProjectController::resolveAudioLoopSample caches a
    // second, fully time-reversed copy of the decoded buffer alongside the
    // forward one) rather than as a runtime playback direction — so
    // AudioLoopProcessor's own render math (natural/resample rate, and every
    // WSOLA/phase-vocoder continuity assumption) needs no changes at all:
    // it just plays forward through whichever buffer it was handed.
    // sourceOffsetSeconds is still measured against THAT buffer (reversed or
    // not), same as always.
    bool reversed = false;

    // Transpose in semitones, cents as the fraction. Keeps the clip's
    // timing in every stretchMode: a pitched clip renders through the
    // WSOLA/phase-vocoder engine even in Natural, see
    // AudioLoopProcessor::renderWindow. 0 = untouched, byte-identical to
    // a clip without it. Clamped to [-24, +24].
    double pitchSemitones = 0.0;

    // AudioLoop editor Tier 1 (per-clip gain/fade/mute — see
    // the removed spec 2026-08-30-audio-loop-editor-tier1-design (git history)
    // §1.1). gainDb is stored in dB because that's what the inspector shows
    // and what a project file should be readable as; converted to a linear
    // multiplier exactly once, on the message thread, in
    // ProjectController::resolveAudioLoopTracks — the audio thread never
    // calls pow()/Decibels::decibelsToGain (see
    // AudioLoopProcessor::ResolvedClip::gainLinear). -60 is a sentinel
    // treated as exact silence (0.0 linear), not merely a very quiet gain.
    double gainDb = 0.0;   // [-60, +12]; -60 is treated as silence

    // Fade lengths are in BEATS, not seconds — same tempo-reflows-for-free
    // reasoning startBeat/lengthBeats already give above. A fade is a
    // timeline-domain envelope in every stretchMode, so it needs no
    // effectiveStretchSecondsPerBeat conversion anywhere — see
    // AudioLoopProcessor.cpp's renderWindow() for the exact per-sample
    // formula. Each curve is the same fixed-midpoint quadratic Bezier
    // tension CurveLfoPoint::curve already establishes above (0 = linear).
    double fadeInBeats = 0.0;    // 0 = no fade
    double fadeInCurve = 0.0;
    double fadeOutBeats = 0.0;   // 0 = no fade
    double fadeOutCurve = 0.0;

    // True skips this clip entirely at render (both the master mixdown and
    // its own track's bus) — skipped, not deleted, so muting is reversible
    // with no data loss.
    bool muted = false;

    // Display only, never read by the audio thread. An empty name shows the
    // sample's file name; an empty colour ("#rrggbb" otherwise) takes the
    // track's own colour, same look as an Arrangement clip.
    juce::String name;
    juce::String colour;

    bool operator== (const AudioLoopClipDescriptor&) const = default;
};

// One track on a NodeKind::AudioLoop node — an ordered clip list, plus
// per-track mute/solo (AudioLoop editor Tier 1 — see
// AudioLoopClipDescriptor's own per-clip gain/fade/mute fields above for the
// sibling addition landing in the same pass). Array position IS this
// track's identity: it's what NodeDescriptor::audioLoopTracks' own index
// and this track's live output port/JUCE bus both key off, the same
// "identity = declaration order" precedent Mixer's own inputs already
// establish for audioChannelRangeForPort — see GraphModel::
// addAudioLoopTrack/removeAudioLoopTrack.
struct AudioLoopTrackDescriptor
{
    std::vector<AudioLoopClipDescriptor> clips;   // arbitrary order, not required sorted by startBeat

    // Both persist as authored. The RESOLUTION of the two into a single
    // per-track audibility (mute beats solo; audible when nothing on the
    // node is soloed, or this track is one of the soloed ones) is NOT
    // persisted and does not reach the audio thread as two separate flags —
    // computed once per commit, message-thread only, in
    // ProjectController::resolveAudioLoopTracks. See
    // AudioLoopProcessor::ResolvedTrack::audible.
    bool muted = false;
    bool soloed = false;

    // Display only. Empty name shows "Track N"; empty colour takes the
    // UI's per-index palette (ui/src/lib/trackColors.ts).
    juce::String name;
    juce::String colour;

    bool operator== (const AudioLoopTrackDescriptor&) const = default;
};

// One button on a NodeKind::ButtonMacro node - just id + user-given name,
// the "content doesn't fit params/ports, give it its own array" precedent
// NodeDescriptor::audioLoopTracks/curvePoints already establish. `id` is
// stable for the button's own lifetime (not renumbered on a sibling's
// removal - same reasoning MidiSwitch's own Midi-In port ids stay stable,
// see GraphModel.h's addMidiSwitchInput/removeMidiSwitchInput comment) -
// GraphModel::addButtonMacroButton reuses the lowest currently-unused id in
// [1, ButtonMacroButtonProcessor::maxButtons], and it's what
// ButtonMacroButtonProcessor::controlOutPortId/midiOutPortId derive each
// button's own port pair from.
struct ButtonMacroButton
{
    uint32_t id = 0;
    juce::String name;
};

// One recorded take on a NodeKind::Resampler node — see the design spec's
// "Sections" section. samplePath is the sole persisted truth (mirrors
// NodeDescriptor::samplePath's own precedent exactly): the decoded audio
// lives only in the live ResamplerPlaybackProcessor's triple buffer,
// reloaded from disk by ProjectController::reloadLiveResamplerNodes on
// undo/redo/project-load, never embedded in the project file itself.
// lengthBeats/sourceBpm/durationSeconds/preRollSeconds are all captured
// once at finalization time and never recomputed — sourceBpm in
// particular is deliberately NOT re-derived from the project's current
// tempo on load, since a section's musical length is fixed at the moment
// it was captured (see the design spec's "Grid-edge maths against a
// changing tempo" open risk).
// One recorded segment. Since the length-slicing rework
// (the removed spec 2026-09-02-resampler-length-slicing-design (git history)) a
// whole capture SESSION writes one WAV and each segment is a range into it,
// rather than every segment costing its own file. Slicing happens on demand,
// at export and at Convert to Sampler.
struct ResamplerSection
{
    juce::String name;              // user-renameable, defaults to the file's stem plus the segment number
    juce::String samplePath;        // the session WAV; the sole persisted truth, samplePath's own precedent

    // This segment's own musical start within samplePath. 0 for a section
    // recorded before the rework (a per-segment file is exactly a session
    // file holding one segment at offset 0), which is why the default is
    // what makes those load back correctly with no migration step.
    double startSeconds = 0.0;

    double lengthBeats = 0.0;       // musical length, so a section knows its own size

    // The Length this segment was being CUT at, which is not the same as
    // lengthBeats above: a partial (the head before the session's first
    // boundary, the tail after its last) is shorter than the length that was
    // cutting it. The node's waveform box is a canvas of exactly this many
    // beats, so a partial reads as the fraction of a segment it really is
    // rather than filling a box sized to itself. 0 means "no nominal length"
    // - Length = Free, or a section saved before this was carried - and the
    // UI falls back to rounding lengthBeats up to whole bars.
    double nominalLengthBeats = 0.0;

    double sourceBpm = 0.0;         // the tempo it was captured at; reserved for future stretch
    double durationSeconds = 0.0;   // musical duration, from startSeconds forward

    // How much valid audio exists in the file BEFORE startSeconds that a
    // negative Start Offset may reach back into. A look-back allowance, not
    // a copied head: for segment N it is simply how much of segment N-1's
    // tail sits in front of it in the same continuous session file.
    double preRollSeconds = 0.0;
};

// One pad of a NodeKind::DrumKit node. samplePath is the sole persisted
// truth, samplePath's own precedent: the decoded audio lives only in
// ProjectController's sample cache and the live DrumKitProcessor. An empty
// name means "derive it from the file name" (drumPadDisplayName).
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

    // Node grouping: invalidNodeId (0) means "lives at the project root."
    // Meaningful for every node kind, not just one — so declared
    // unconditionally rather than alongside the kind-specific fields below.
    // Never touched by GraphModel's live wiring/Tarjan check directly; see
    // NodeKind::Group's own comment.
    NodeId parentGroupId = invalidNodeId;

    // The user-editable display name shown on the node's own box —
    // meaningful for every kind (GraphModel::renameNode), not just Group and
    // Macro, which predate the generic rename and keep their own dedicated
    // setters (setGroupName/setMacroName) for their own call sites. Falls
    // back to a per-kind default label in the UI when empty (e.g. "Group",
    // "Macro", or the node kind's own name). Persisted via ProjectState's
    // groupName property (named for its Group/Macro origin, reused as-is
    // rather than renamed to avoid an unrelated save-format churn) whenever
    // non-empty, for every kind.
    juce::String name;

    // The user's own per-node background accent color, any node kind, set
    // via the canvas context menu's "Color" submenu (a palette of curated
    // swatches plus a free-form custom picker — see ui/src/lib/nodeColor.ts,
    // which owns the palette and the header-tint/contrast-text math). A
    // literal hex string ("#rrggbb"), unlike noteColor below which is a
    // token KEY — this feature explicitly wants an arbitrary custom color,
    // not just a fixed set, so there is no token table to keep it opaque
    // against. Empty means "no override, use the default node-box look."
    juce::String nodeColor;

    // The node's editor panel view state (grid, snap, tool toggles), any
    // kind. A JSON string the frontend owns and the backend never parses:
    // only the editor reads it, so a new toggle needs no C++ change. View
    // state, never undo-tracked, like pianoRollScrollX/Y. Empty means the
    // editor's own defaults. Mirrored in ui/src/types.ts.
    juce::String editorView;

    // Tunnel In/Out only: the channel name that links tunnels together (see
    // NodeKind::TunnelIn). Empty means unlinked. Compared as-is; callers
    // trim it before storing.
    juce::String tunnelChannel;

    // M11: populated only when kind == PluginInstance and the plugin
    // declares more than one input bus — see PluginBusDescriptor's own
    // comment. Empty for every other node kind and for a plugin with only
    // its main input bus, matching the "only meaningful for one NodeKind"
    // precedent midiNotes/samplePath already established below.
    std::vector<PluginBusDescriptor> pluginInputBuses;
    juce::Point<float> canvasPosition;    // UI concern but stored here so
                                           // layout survives reloads

    // Overview panel: true when the user has referenced this node in the
    // Overview canvas. Meaningful for every node kind, since the Overview
    // applies no kind filter (a Group box's exposed member knobs are exactly
    // the kind of thing worth referencing).
    bool inOverview = false;

    // Where this node sits in the OVERVIEW canvas. Deliberately independent
    // of canvasPosition, so rearranging the graph never disturbs a
    // performance layout and vice versa. Meaningless while inOverview is
    // false.
    juce::Point<float> overviewPosition;

    // populated only when kind == PluginInstance
    juce::String pluginIdentifier;
    enum class Format { VST3, AU, CLAP } pluginFormat {};

    // DESIGN NOTE: §3's NodeDescriptor has no name/vendor fields, but §6.2's
    // device node header ("plugin name, vendor, a small format badge") needs
    // something to display — juce::PluginDescription::name/manufacturerName,
    // captured at load time rather than re-derived from pluginIdentifier (a
    // path/identifier string) every time the UI renders.
    juce::String pluginName;
    juce::String pluginVendor;

    // M8, §7: a snapshot of AudioPluginInstance::getStateInformation() —
    // only ever populated right before a project save (ProjectController::
    // saveProjectToFile) or right after loadInto() rebuilds this descriptor
    // from a saved tree (ready for setStateInformation() to restore it into
    // the freshly-reloaded live instance). Empty the rest of the time; not
    // kept continuously in sync with the live processor the way params are,
    // since capturing it on every parameter tweak would mean calling into
    // the plugin far more often than the "only at save time" contract needs.
    juce::MemoryBlock pluginState;

    // M9, §5.3/§8: true if this plugin was loaded via
    // ProjectController::loadPluginSandboxed() rather than loadPlugin() —
    // its live processor is a SandboxedPluginNode running the actual plugin
    // out-of-process, not a juce::AudioPluginInstance running it in this
    // one. Persisted (ProjectState.cpp) so ProjectController::
    // reloadLivePluginNodes() (undo/redo, project load) reloads it the same
    // way it was originally loaded rather than silently falling back to the
    // in-process path and losing the isolation the user asked for.
    bool sandboxed = false;

    // Parallel graph render, audit item A7: this plugin node's task only
    // ever renders on the audio thread, never a worker, for plugins that
    // break when processed from another thread (thread-local state, globals
    // shared across instances). Every flagged node is thereby serialised
    // against every other flagged one too. Plugin nodes only; persisted.
    bool audioThreadOnly = false;

    // Subgraph freeze, any kind. frozenBy is non-zero on every member of a
    // frozen set and names the set's target; the target names itself. A
    // member's processor is suspended, and the target's Out ports resolve to
    // a hidden FreezePlayerProcessor looping `freezeFile`. The freeze* fields
    // are set on the target only. freezeLengthBeats > 0 marks a target.
    // See ProjectController::freezeNode.
    NodeId frozenBy = invalidNodeId;
    juce::String freezeFile;
    double freezeStartBeats = 0.0;
    double freezeLengthBeats = 0.0;
    int freezeStartBar = 0;   // 0-based, for display only
    int freezeBars = 0;

    [[nodiscard]] bool isFrozen() const noexcept { return frozenBy != 0; }
    [[nodiscard]] bool isFreezeTarget() const noexcept { return frozenBy == id && freezeLengthBeats > 0.0; }

    // A copy (duplicate, paste, preset) is never frozen.
    void clearFreeze()
    {
        frozenBy = invalidNodeId;
        freezeFile = {};
        freezeStartBeats = freezeLengthBeats = 0.0;
        freezeStartBar = freezeBars = 0;
    }

    // M10: populated when kind == PianoRoll, Sequencer, or MidiRecorder —
    // all three share this exact shape (a looping list of beat-positioned
    // MIDI notes) rather than each inventing their own, so Sequencer and
    // MidiRecorder ride PianoRoll's persistence/bridge plumbing unchanged.
    // For a Sequencer node every note's pitch is always 60 (C3, forced by
    // ProjectController::setSequencerSteps) and lengthBeats is that step's
    // Decay (gate length), not an independently-authored note length. For a
    // MidiRecorder node this is the most recently committed take (or empty
    // before any take is recorded) — see NodeKind::MidiRecorder's own
    // comment for why it's never played back, only ever a static freeze.
    // See MidiNoteDescriptor's own comment for why beats rather than
    // samples/seconds.
    std::vector<MidiNoteDescriptor> midiNotes;
    double patternLengthBeats = 16.0;   // loops - four bars at 4/4
    // PianoRoll only: CC, pitch-bend and mod lanes (PianoRollLane).
    std::vector<PianoRollLane> pianoRollLanes;

    // Populated only when kind == CurveLfo or Saturation — the node's user-
    // drawn waveform (CurveLfo) or Custom transfer curve (Saturation: x 0..1
    // is shaper input -1..+1, at least two points, first at x = 0 and last
    // at x = 1, see ProjectController::setSaturationCurve),
    // see CurveLfoPoint's own comment. Always kept sorted ascending by x,
    // with at least one point (ProjectController::setCurveLfoPoints refuses
    // an empty list rather than letting a curve become unevaluable) and at
    // most CurveLfoProcessor::maxPoints.
    std::vector<CurveLfoPoint> curvePoints;

    // Populated only when kind == Oscillator — the single-cycle waveform a
    // user draws for OscillatorProcessor::Waveform::Custom (the "Custom"
    // choice in the Waveform selector). Reuses CurveLfoPoint verbatim (x is
    // phase [0, 1), y is amplitude [-1, 1], curve is per-segment tension) and
    // the same sort/clamp/at-most-CurveLfoProcessor::maxPoints contract as
    // curvePoints above — a distinct field rather than an overload of
    // curvePoints so no kind check anywhere has to special-case two kinds.
    // OscillatorProcessor pre-renders it to a wavetable on setWaveformCurve;
    // the audio thread never walks the point list directly. Mirrored in
    // ui/src/types.ts.
    std::vector<CurveLfoPoint> oscillatorWaveform;

    // M10 polish: populated only when kind == Sampler. Only the file *path*
    // is persisted (mirrors pluginIdentifier's own precedent exactly) — the
    // sample audio itself lives only in the live SamplerProcessor's triple
    // buffer, reloaded from samplePath on undo/redo/project-load
    // (ProjectController::reloadLiveSamplerNodes) rather than embedded in
    // the project file. sampleFileName is display-only (samplePath's
    // juce::File::getFileName(), captured at load time so the UI doesn't
    // need to parse a path).
    juce::String samplePath;
    juce::String sampleFileName;

    // Populated only when kind == DrumKit: pad i answers MIDI note 36 + i.
    // Separate from samplePath above, which stays the single-sample kinds'
    // field (NodeKindTraits::holdsSample is false for DrumKit). Reloaded
    // into the live processor by ProjectController::reloadLiveDrumKitNodes.
    std::array<DrumPadDescriptor, kDrumKitPadCount> drumPads {};

    // Populated only when kind == PianoInput — the hardware MIDI input
    // device this node forwards. Only the identifier is authoritative
    // (mirrors samplePath's own "path is the sole persisted truth"
    // precedent); midiInputDeviceName is display-only, captured from
    // juce::MidiDeviceInfo at the moment the id is set so the UI can label
    // a since-unplugged device without re-enumerating. Empty on a freshly
    // added node with no device chosen yet. The live device is opened/closed
    // by ProjectController (message-thread only), never from here.
    juce::String midiInputDeviceId;
    juce::String midiInputDeviceName;

    // Populated only when kind == MidiOutput: the hardware MIDI output
    // device the node sends to. Same contract as midiInputDeviceId/Name
    // just above: the id is the persisted truth, the name is display-only.
    juce::String midiOutputDeviceId;
    juce::String midiOutputDeviceName;

    // MidiSwitch: populated only when kind == MidiSwitch. mode/gridDivision
    // ride as ordinary stepped ParamDescriptors (ProjectController::
    // buildDescriptor) since they're plain scalar choices the generic
    // setParam/ParamKnob machinery already handles; these fields are the
    // structured, per-input data a knob can't represent — mirrors how a
    // Sequencer step's Velocity/Decay live on midiNotes rather than as
    // node params.
    std::optional<PortId> midiSwitchActiveInput;   // authoritative "currently playing," for display/persistence
    std::optional<PortId> midiSwitchQueuedInput;   // a pending manual switch, cleared once it lands
    std::vector<MidiSwitchRotationStep> midiSwitchRotation;
    std::vector<MidiSwitchInputWeight> midiSwitchWeights;

    // Populated only when kind == AudioLoop. Array order == track identity
    // — see AudioLoopTrackDescriptor's own comment. loopModeParamId/
    // triggerModeParamId (stepped ParamDescriptors, same precedent as
    // MidiSwitch's mode above) aren't here; this only holds the structured,
    // per-track/per-clip data a knob can't represent.
    std::vector<AudioLoopTrackDescriptor> audioLoopTracks;
    double audioLoopLengthBeats = 16.0;   // node-level, matches patternLengthBeats's own precedent

    // AudioSwitch: populated only when nodeKindUsesAudioSwitchEngine (kind),
    // so ModSwitch shares these fields. Mode/gridDivision
    // ride as ordinary stepped ParamDescriptors, same precedent as MidiSwitch's
    // own fields just above — these are the structured, per-input data a knob
    // can't represent. Distinct AudioSwitch*-typed fields rather than reusing
    // MidiSwitch's, for ProjectState's ValueTree-identifier hygiene (see
    // ProjectState.cpp); the native-bridge JSON layer collapses both kinds'
    // fields onto the same wire keys (GraphStateSerialization.cpp's nodeDescriptorToVar),
    // since a node instance only ever populates one kind's fields.
    std::optional<PortId> audioSwitchActiveInput;
    std::optional<PortId> audioSwitchQueuedInput;
    std::vector<AudioSwitchRotationStep> audioSwitchRotation;
    std::vector<AudioSwitchInputWeight> audioSwitchWeights;

    // Button Macro: populated only when kind == ButtonMacro - one entry per
    // currently-declared button, in declaration order. See
    // ButtonMacroButton's own comment; ProjectController::buildDescriptor's
    // NodeKind::ButtonMacro case builds this node's two ports per entry
    // here (Control Out id 2*id-1, Midi Out id 2*id).
    std::vector<ButtonMacroButton> buttonMacroButtons;

    // Populated only when kind == Note. The whole content of an annotation
    // node. noteColor is a KEY, not a color value — see the design spec's
    // "Color is a token key" section; the backend stores it opaquely and
    // the frontend maps it to a --loom-color-* token. Width/height are the
    // user's own resize, persisted so a note keeps the shape it was given
    // (deliberately independent of canvasPosition, same "layout survives
    // reloads" reasoning that field's own comment gives).
    juce::String noteText;
    int          noteFontSize = 13;
    juce::String noteColor { "neutral" };
    float        noteWidth  = 240.0f;
    float        noteHeight = 140.0f;

    // Meter box size in canvas units. Only meaningful for NodeKind::Meter -
    // the same "only meaningful for one kind" precedent noteWidth/noteHeight
    // and samplePath already establish. Every advanced view (see
    // the removed spec 2026-08-30-meter-node-views-design (git history)) needs
    // real estate a fixed-size node cannot give it. Deliberately a separate
    // pair rather than generalizing noteWidth/noteHeight into a shared
    // boxWidth/boxHeight - that would require migrating an already-persisted
    // field for no behavioural gain (see the design spec's own "Descriptor
    // and persistence" section).
    // 364 tall, not 220: the Level view's own natural content height (L/R
    // gauges + the graduation ladder + the peak/rms/true/max-clip/selects
    // footer) is ~310px, plus the view tab row, so a freshly dropped Meter
    // at 220 clipped its footer under the box's overflow:hidden.
    float meterWidth  = 280.0f;
    float meterHeight = 364.0f;

    // PianoRoll box size in canvas units and the note grid's own scroll
    // offset in pixels. Only meaningful for NodeKind::PianoRoll. The size is
    // an undoable edit like meterWidth/meterHeight. The scroll is view state:
    // saved with the project, never an undo step.
    float pianoRollWidth   = 340.0f;
    float pianoRollHeight  = 260.0f;
    float pianoRollScrollX = 0.0f;
    float pianoRollScrollY = 0.0f;

    // Resampler node design: populated only when kind == Resampler. Array
    // order is recording order, oldest first — see ResamplerSection's own
    // comment for why only the path persists. -1 means "nothing selected"
    // (the freshly-created, never-captured-anything state); a stepped
    // ParamDescriptor mirrors this same index for MIDI Learn's jump path
    // (see the design spec's "Navigation" section) but this field, not that
    // param, is what ProjectController/ProjectState treat as authoritative.
    std::vector<ResamplerSection> resamplerSections;
    int resamplerSelectedSection = -1;
};

struct Edge
{
    EdgeId id = invalidEdgeId;
    NodeId fromNode = invalidNodeId; PortId fromPort = 0;
    NodeId toNode   = invalidNodeId; PortId toPort   = 0;

    // Meaningful only when this edge's source port is PortKind::Control —
    // see ModulationRouter. Bipolar depth, as a fraction of the target
    // param's own declared range: delta = amount * modulatorValue *
    // (range.getLength() / 2). Defaults to 0 (inert) rather than 1, so a
    // freshly dropped modulation cable doesn't instantly swing its target -
    // the user dials in a depth afterward via setEdgeAmount.
    float amount = 0.0f;

    // Meaningful only when this edge's source port is PortKind::Control, same
    // as `amount` above. False (bipolar, the original/default behaviour) means
    // the modulator's own [-1, 1] output is used as-is, so the target swings
    // both above and below its base value. True (unipolar) remaps the
    // modulator's [-1, 1] output to [0, 1] before applying `amount` — see
    // ModulationRouter.cpp's own comment at the remap for why [-1,1]->[0,1]
    // rather than [0,1]->[0,1] on a source already reading unipolar (a Macro
    // knob, say): every current Control source (Lfo/NoiseModulator/Macro)
    // publishes on some fixed range of its own, and this flag's whole job is
    // "does this edge only ever push the target upward from base, never
    // below" regardless of what that source's own polarity already is — a
    // unipolar source's [0,1] output remapped through the same formula is
    // untouched (already sits in [0,1]), so one remap correctly covers both
    // cases. Defaults to false so every existing route/project keeps its
    // exact prior behaviour.
    bool unipolar = false;
};

[[nodiscard]] inline bool portKindsCompatible (PortKind sourceKind, PortKind destKind) noexcept
{
    // Audio -> Audio, Midi -> Midi, Control -> Control. No implicit
    // conversion between kinds — a Control edge driving an Audio input, for
    // instance, is a UI/graph-authoring mistake, not a valid connection.
    return sourceKind == destKind;
}

} // namespace loom
