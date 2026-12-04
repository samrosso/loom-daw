// Mirrors the shapes GraphStateSerialization.cpp's nodeDescriptorToVar/edgeToVar
// produce (Source/App/GraphStateSerialization.cpp) and GraphTypes.h defines. Both
// sides need to agree on these — there is no schema shared between them.

export type NodeKind =
  | "gain"
  | "pan"
  | "mixer"
  | "input"
  | "output"
  | "plugin"
  | "pianoroll"
  | "sequencer"
  | "pianoInput"
  // Hardware MIDI destination, see Source/Nodes/MidiOutputProcessor.h.
  | "midiOutput"
  // Audio device input channels, see Source/Nodes/HardwareInputProcessor.h.
  | "hardwareInput"
  | "sampler"
  // 16-pad drum sampler, see Source/Nodes/DrumKitProcessor.h.
  | "drumKit"
  // 16-lane drum step pattern, see Source/Nodes/DrumPatternProcessor.h.
  | "drumPattern"
  | "oscillator"
  | "filter"
  | "parametricEq"
  | "compressor"
  // Multi-mode saturation, see Source/Nodes/SaturationProcessor.h.
  | "saturation"
  // Swept allpass / modulated delays, see Source/Nodes/ChorusProcessor.h,
  // PhaserProcessor.h and FlangerProcessor.h.
  | "chorus"
  | "phaser"
  | "flanger"
  // Live delay-line / HQ phase-vocoder shifter, see Source/Nodes/PitchShifterProcessor.h.
  | "pitchShifter"
  | "reverb"
  | "stereoutility"
  | "meter"
  | "lfo"
  | "envelope"
  | "curveLfo"
  // Audio in, smoothed level out as Control, see Source/Nodes/EnvelopeFollowerProcessor.h.
  | "envelopeFollower"
  // MIDI in, Pitch/Velocity/CC/Aftertouch/Bend out as Control, see Source/Nodes/MidiToControlProcessor.h.
  | "midiToControl"
  | "midiSwitch"
  | "audioSwitch"
  // "Mod Clips": Audio Clips' engine over Control ins/out, see NodeKind::ModSwitch in GraphTypes.h.
  | "modSwitch"
  | "noiseModulator"
  | "scaleFit"
  | "arpeggiator"
  | "midiTranspose"
  // Reshapes Note On velocity, see Source/Nodes/MidiVelocityProcessor.h.
  | "midiVelocity"
  // Internal clock pulse generator, see Source/Nodes/MidiClockProcessor.h.
  | "midiClock"
  // One MIDI In, 2..8 MIDI Outs split by key, velocity, channel or
  // round-robin, see Source/Nodes/MidiSplitterProcessor.h.
  | "midiSplitter"
  | "delay"
  | "macro"
  | "math"
  | "granular"
  | "limiter"
  | "gate"
  // Channel vocoder, see Source/Nodes/VocoderProcessor.h.
  | "vocoder"
  | "pitchTracker"
  | "buttonMacro"
  | "bandsplitter"
  | "stereosplitter"
  | "stereomerger"
  | "fade"
  | "recorder"
  | "midiRecorder"
  | "resampler"
  // One stereo loop with overdub and undo, see Source/Nodes/LooperProcessor.h.
  | "looper"
  | "audioLoop"
  | "note"
  // Cable-free links, see GraphTypes.h's NodeKind::TunnelIn.
  | "tunnelIn"
  | "tunnelOut"
  // Node grouping — mirrors Source/Graph/GraphTypes.h's NodeKind::Group/
  // GroupInput/GroupOutput. None of the three are in PALETTE_KINDS below:
  // a Group is only ever created by collapsing a selection (store.ts's
  // groupSelection), and Group Input/Output are auto-created exactly once
  // per group alongside it — neither is ever spawned empty from the palette.
  | "group"
  | "groupInput"
  | "groupOutput"
  | "unknown";

// The addable node catalogue (§8, M2/M3) — a strict subset of NodeKind.
// "output" joins the M2 set in M3: it's a real
// AudioGraphIOProcessor(audioOutputNode), and M3's acceptance test needs a
// UI-wireable destination for audio to reach the device. "pianoroll" joins
// in M10 — a looping MIDI pattern source, see PianoRollNode.tsx. "plugin"
// spawns an empty PluginInstance node (no ports/params, no live processor)
// that PluginDeviceNode.tsx's picker fills in later via instantiatePlugin().
// "filter"/"compressor"/"chorus"/"reverb"/"stereoutility" (M11
// nodes) all spawn fully-formed, same as gain/pan/mixer — plain ports+params
// devices, no picker/empty-state needed. "lfo" (modulation system) spawns
// fully-formed too, but is rendered by its own bespoke LfoNode.tsx (a live
// waveform visualizer, a Rate control that swaps shape under Sync, and a
// MIDI Retrigger port), not the generic DeviceNode. "sequencer" spawns
// fully-formed (an empty 8-step pattern) — a fixed-pitch (C3) step gate
// sequencer, see SequencerNode.tsx and Source/Nodes/SequencerProcessor.h.
// "pianoInput" spawns fully-formed (a single MIDI Out port, no params) — a
// hardware MIDI controller source, forwarding a selected input device's
// messages unchanged; rendered by its own bespoke PianoInputNode.tsx, whose
// device dropdown is fed by getMidiDeviceOptions()/onMidiDeviceUpdate.
// Deliberately independent of Settings > MIDI (that global device is only
// for MIDI Learn) — see Source/Nodes/PianoInputProcessor.h.
// "meter" spawns fully-formed too (plain Audio In/Out, no params — see
// Source/App/ProjectController.cpp's NodeKind::Meter case) but, like
// "mixer"/"lfo", is rendered by its own bespoke MeterNode.tsx rather than
// the generic DeviceNode — see nodes/meterShared.tsx's AdvancedDbMeter.
// "oscillator" spawns fully-formed (MIDI In + Audio Out, its full param
// set defaulted) — a polyphonic MIDI-triggered synth-tone source; also carries an
// optional mono FM In audio port (`OscillatorProcessor::fmAmountParamId`'s
// `FM Amount` param scales it) for patchable audio-rate phase modulation from
// any other node's audio output — still rendered by the generic `DeviceNode`,
// no bespoke component needed.
// "envelope" spawns fully-formed too (Control Mod Out + MIDI Retrigger In,
// Rate/Sync/Attack/Decay/Sustain/Release params) — a tempo-synced/free-
// running ADSR-shaped modulation source, see
// Source/Nodes/EnvelopeProcessor.h; rendered by its own bespoke
// EnvelopeNode.tsx (an ADSR curve visualizer, plus the same Rate-swaps-
// shape-under-Sync treatment "lfo" gets), not the generic DeviceNode.
// "curveLfo" spawns fully-formed too (Control Mod Out + MIDI Retrigger In,
// Rate/Sync/Phase params, seeded with a default two-point triangle
// curvePoints) — a free-running/tempo-synced modulation source whose
// waveform is a user-drawn curve rather than a fixed formula, see
// Source/Nodes/CurveLfoProcessor.h; rendered by its own bespoke
// CurveLfoNode.tsx (a curve preview plus an "Edit" button opening
// CurveLfoEditor.tsx's canvas), not the generic DeviceNode.
// "noiseModulator" spawns fully-formed (Control Mod Out + MIDI Retrigger
// In, Rate/Sync params) — a free-running/tempo-synced noise modulation
// source, structurally identical to "lfo", see
// Source/Nodes/NoiseModulatorProcessor.h; rendered by the generic
// DeviceNode, no bespoke component needed. "scaleFit" spawns fully-formed
// (MIDI In/Out, stepped Root/Scale params) — see
// Source/Nodes/ScaleFitProcessor.h; also generic DeviceNode. "midiTranspose"
// spawns fully-formed (MIDI In/Out, a single plain Semitones knob) — shifts
// every incoming note's pitch by a fixed number of semitones, see
// Source/Nodes/MidiTransposeProcessor.h; also generic DeviceNode. "delay"
// spawns fully-formed (Audio In/Out, its full Sync/Time/Feedback/Filter/
// Freeze/Dry-Wet param set defaulted) — an Ableton-Delay-style stereo delay,
// see Source/Nodes/DelayProcessor.h; rendered by its own bespoke
// DelayNode.tsx (conditional Sync/Link visibility, an echo-pattern
// visualizer), not the generic DeviceNode. "macro" spawns with exactly ONE
// knob (a 0..1 control with its own Control Out port) — the user adds up to
// 16 total, renames the node and each knob, and wires each knob's output
// into any modulatable param; see Source/Nodes/MacroProcessor.h. Rendered by
// its own bespoke MacroNode.tsx, since add/remove/rename-per-knob is
// structure the generic DeviceNode has no way to express. "bandsplitter"
// spawns fully-formed (Audio In, three Audio Outs — Low/Mid/High, each its
// own stereo bus) — a 3-band crossover, see
// Source/Nodes/BandSplitterProcessor.h; rendered by its own bespoke
// BandSplitterNode.tsx (three mixer-style ChannelDbMeter strips, one per
// output band), not the generic DeviceNode. "recorder" spawns fully-formed
// (Audio In -> Audio Out passthrough, Arm/Monitor/Input Gain/Bit Depth
// params) — taps its input to a real WAV file on disk while armed and
// transport is playing, see Source/Nodes/RecorderProcessor.h; rendered by
// its own bespoke RecorderNode.tsx (a live armed/recording readout, an
// elapsed-time counter, and a Peak/RMS meter fed by "recorder-state-update"
// below), not the generic DeviceNode. "midiRecorder" spawns fully-formed
// (MIDI In -> MIDI Out passthrough, a single Arm param) — captures whatever
// MIDI flows through it into an editable pattern while armed and transport
// is playing, but never plays that pattern back through MIDI Out itself
// (a freeze/tap utility, not a looper) — see
// Source/Nodes/MidiRecorderProcessor.h. Rendered by its own bespoke
// MidiRecorderNode.tsx (arm/record UI + take history, same shape as
// RecorderNode.tsx, plus a compact pattern preview and an "Edit" button
// opening the shared PianoRollEditorPanel), not the generic DeviceNode.
// "audioLoop" spawns with exactly one
// empty track (matching AudioLoopProcessor's own constructor) — a
// multitrack sample arrangement node, MIDI In + a master Audio Out + one
// Audio Out per track (grown/shrunk live, see GraphModel::
// addAudioLoopTrack/removeAudioLoopTrack), edited through a modal overlay
// (AudioLoopEditor.tsx) — see Source/Nodes/AudioLoopProcessor.h. Rendered
// by its own bespoke AudioLoopNode.tsx (per-track waveform thumbnails, a
// shared playhead, Loop/Trigger mode selectors, an "Edit" button), not the
// generic DeviceNode. "audioSwitch" spawns fully-formed (2 self-growing
// Audio-In ports, one fixed Audio Out, one fixed Trigger In — matching
// "midiSwitch"'s own shape/cap/floor exactly, see
// Source/Nodes/AudioSwitchProcessor.h) — an audio source switcher,
// crossfading (not passing through untouched) between whichever one input
// is currently active. Rendered by its own bespoke AudioSwitchNode.tsx
// (+ nodes/audioSwitchShared.ts), a near-mechanical port of
// MidiSwitchNode.tsx with audio-kind ports instead of MIDI.
// "buttonMacro" spawns with exactly ONE button (a momentary press/release
// gate with its own Control Out AND its own Midi Out port) - the user adds
// up to 16 total, renames the node and each button, and wires each
// button's two outputs into any modulatable param / MIDI-in; see
// Source/Nodes/ButtonMacroButtonProcessor.h. "macro" above is a sibling
// (renamed "Knob Macro" in the palette label only - see LABELS below) for
// draggable-value knobs; this is for momentary press/release gestures
// instead. Rendered by its own bespoke ButtonMacroNode.tsx, same "add/
// remove/rename-per-row is structure the generic DeviceNode can't express"
// reasoning "macro" already established.
// "stereosplitter" spawns fully-formed (Audio In, two mono Audio Outs -
// Left/Right) and "stereomerger" its mirror image (two mono Audio Ins,
// one stereo Audio Out) - pure L/R channel routing, no params at all; see
// Source/Nodes/StereoSplitterProcessor.h / StereoMergerProcessor.h. Both
// render through the generic DeviceNode (store.ts's FLOW_TYPE remaps
// both to "device") - no bespoke component needed since there's nothing
// beyond the port list itself (DeviceNode already stacks multiple
// same-direction ports, same as it does for Compressor's Sidechain).
// "fade" spawns fully-formed (two stereo Audio Ins, one stereo Audio Out,
// one "Balance" knob [-1, 1]) - an equal-power crossfader, NOT a linear
// balance like Pan; see Source/Nodes/FadeProcessor.h. Also renders through
// the generic DeviceNode (store.ts's FLOW_TYPE remap), same as
// stereosplitter/stereomerger - a plain ports+params device.
// "note" spawns fully-formed (zero ports, zero params, zero live processor
// at all - see GraphModel.cpp's createProcessorForKind comment) - a canvas
// annotation, a resizable colored sticky note holding user-typed plain
// text; see Source/Graph/GraphTypes.h's NodeKind::Note. Rendered by its own
// bespoke NoteNode.tsx (double-click to edit, a small font-size/color
// toolbar, NodeResizer for the box itself), never the generic DeviceNode -
// there is no ports/params row to lay out at all, the same "genuinely
// different shape" reasoning bandsplitter/macro's own bespoke components
// already established, just with nothing left to show instead of more to
// show.
// "resampler" spawns fully-formed (stereo Audio In, MIDI Trigger In,
// stereo Audio Out; Arm/Input Gain/Snap on the capture half, Play Gain/
// Start Offset/Loop/Section on the playback half — see
// the removed spec 2026-09-01-resampler-node-design (git history)) — a
// feedback-safe "capture this chain's own output, play it back as a
// one-shot" node, backed by two live graph nodes sharing state, the same
// "own component, own live readout" reasoning "recorder" already
// established, just doubled (a capture half AND a playback half instead
// of one passthrough processor) — see Source/Nodes/ResamplerProcessor.h.
// Rendered by its own bespoke ResamplerNode.tsx (an armed/capturing
// readout, a Peak/RMS meter, section Prev/Next navigation, and a Trigger
// button), not the generic DeviceNode.
// "parametricEq" spawns fully-formed (stereo Audio In/Out, 8 bands of
// On/Type/Freq/Gain/Q/Slope plus Output Gain) — see
// Source/Nodes/ParametricEqProcessor.h. Rendered by its own bespoke
// ParametricEqNode.tsx (a draggable response curve over a live analyzer,
// plus every band's controls), not the generic DeviceNode.
export const PALETTE_KINDS = [
  "gain",
  "pan",
  "mixer",
  "output",
  "hardwareInput",
  "pianoroll",
  "sequencer",
  "drumPattern",
  "pianoInput",
  "midiOutput",
  "plugin",
  "sampler",
  "drumKit",
  "oscillator",
  "filter",
  "parametricEq",
  "compressor",
  "saturation",
  "chorus",
  "phaser",
  "flanger",
  "pitchShifter",
  "reverb",
  "stereoutility",
  "meter",
  "lfo",
  "envelope",
  "curveLfo",
  "envelopeFollower",
  "midiToControl",
  "midiSwitch",
  "audioSwitch",
  "modSwitch",
  "noiseModulator",
  "scaleFit",
  "arpeggiator",
  "midiTranspose",
  "midiVelocity",
  "midiClock",
  "midiSplitter",
  "delay",
  "macro",
  "math",
  "granular",
  "limiter",
  "gate",
  "vocoder",
  "pitchTracker",
  "buttonMacro",
  "bandsplitter",
  "stereosplitter",
  "stereomerger",
  "fade",
  "recorder",
  "midiRecorder",
  "resampler",
  "looper",
  "audioLoop",
  "note",
  "tunnelIn",
  "tunnelOut",
] as const;
export type PaletteNodeKind = (typeof PALETTE_KINDS)[number];

export type PortKind = "audio" | "midi" | "control";
export type PortDirection = "in" | "out";

export interface PortDescriptor {
  id: number;
  name: string;
  kind: PortKind;
  direction: PortDirection;
  channels: number;
  // Control Out ports only: the source's native output range, mirroring
  // GraphTypes.h's PortDescriptor::controlRangeMin/Max. Absent elsewhere.
  controlRangeMin?: number;
  controlRangeMax?: number;
}

export interface ParamDescriptor {
  id: number;
  name: string;
  value: number;
  rangeStart: number;
  rangeEnd: number;
  exposed: boolean;
  // The value a double-click on this param's knob resets to — mirrors
  // Source/Graph/GraphTypes.h's ParamDescriptor::resetValue. Set once when
  // the node/plugin param is first created and never mutated afterward,
  // unlike `value` above (which is that same C++ struct's confusingly-named
  // `defaultValue` field, mutated on every setParam — see its own comment).
  resetValue: number;
  // Modulation system — mirrors Source/Graph/GraphTypes.h's ParamDescriptor.
  // A discrete choice (e.g. Filter's Mode), not a continuous value — never
  // offered as a modulation target (see GraphModel::setControlTarget).
  stepped: boolean;
  // True for a perceptually-logarithmic param (frequency/cutoff, sustain;
  // not gain, which is already dB) — mirrors Source/Graph/GraphTypes.h's ParamDescriptor::
  // logarithmic, set once server-side from the param's own name. Backend-
  // authoritative: ModulationRouter reads the same flag to apply a Control
  // edge's depth as a percentage of this param's logarithmic sweep rather
  // than a fixed linear amount (see that field's own C++ comment for why —
  // this is the LFO-into-a-frequency-knob "speed changes with register"
  // fix), and Knob.tsx's own `logarithmic` sweep now just reads this
  // instead of DeviceNode.tsx re-guessing from the name independently.
  logarithmic: boolean;
  // Set when this param has a Control input port created for it (see
  // ProjectController::setControlTarget) — an incoming Control edge
  // additively modulates the knob's own (still live-draggable) value on
  // top, summed if multiple edges target it. Absent, not present-as-0/null,
  // when unmapped — see BridgeModule::nodeDescriptorToVar's param loop.
  mappedControlPort?: number;
  // Node grouping — mirrors Source/Graph/GraphTypes.h's ParamDescriptor.
  // True once this param (on a MEMBER node) has been exposed onto its
  // parent Group's own knob strip via the "grp" button next to "mod" in
  // ParamKnob (DeviceNode.tsx). Distinct from `exposed` above, which is an
  // unrelated "shown as a knob on the SAME node" flag.
  exposedToGroup: boolean;
  // Present only on a GROUP's own mirrored copy of a member's exposed
  // param — the real node/param a write to this knob redirects to. Set
  // together, always both-or-neither.
  groupExposedFromNode?: number;
  groupExposedFromParam?: number;
}

// M11 — mirrors Source/Graph/GraphTypes.h's PluginBusDescriptor. One entry
// per input bus a plugin declares beyond its main one (e.g. a sidechain
// input), enabled or not — a disabled bus has no corresponding entry in
// `ports`, which is what PluginDeviceNode.tsx's toggle uses this list for.
// Subgraph freeze: what a freeze target rendered. See NodeDescriptor.freeze.
export interface FreezeInfo {
  startBar: number;
  bars: number;
  fileName: string;
  missing: boolean;
}

export interface PluginBusDescriptor {
  busIndex: number;
  name: string;
  defaultChannels: number;
  enabled: boolean;
}

// M10 — mirrors Source/Graph/GraphTypes.h's MidiNoteDescriptor. Beats, not
// samples/seconds — see that struct's own comment for why.
export interface MidiNoteDescriptor {
  pitch: number;
  startBeat: number;
  lengthBeats: number;
  velocity: number;
  // Play probability 0..1, Sequencer only. Absent means 1 (always plays).
  chance?: number;
  // Sequencer only (GraphTypes.h). Hits per step 1..4, absent means 1.
  ratchet?: number;
  // Sequencer only. SequencerProcessor::Condition, absent means 0 (always).
  condition?: number;
  // Sequencer only. 1 ties the step legato into the next, absent means none.
  link?: number;
  // Piano Roll: stable identity within the pattern (GraphTypes.h). Absent
  // or 0 means unassigned; withNoteIds fills it.
  id?: number;
}

// Piano Roll v2 lanes, mirrors GraphTypes.h's PianoRollLane. A value is
// [0, 1]; points use the pattern's beats, sorted. kind 0 CC, 1 pitch
// bend, 2 mod (a Control Out port, portIdForPianoRollLane = 100 + id).
export interface PianoRollLanePoint {
  beat: number;
  value: number;
  tension?: number;
}

export type PianoRollLaneKind = 0 | 1 | 2;

export interface PianoRollLane {
  id: number;
  kind: PianoRollLaneKind;
  cc: number;
  points: PianoRollLanePoint[];
}

export const MAX_PIANO_ROLL_LANES = 8;
export const MAX_PIANO_ROLL_LANE_POINTS = 512;

// AudioLoop — mirrors Source/Graph/GraphTypes.h's StretchMode. Which
// algorithm makes a clip's audio fill exactly lengthBeats at the project's
// current tempo instead of playing at the source file's own native rate —
// see AudioLoopProcessor.h's own "time-stretch state" DESIGN NOTE. Natural
// is the default and reproduces this node's original (pre-time-stretch)
// behavior unchanged.
export const AUDIO_LOOP_STRETCH_MODES = [
  { value: 0, label: "Natural" },
  { value: 1, label: "Resample" },
  { value: 2, label: "WSOLA" },
  { value: 3, label: "Phase Vocoder" },
] as const;

// AudioLoop — mirrors Source/Graph/GraphTypes.h's AudioLoopClipDescriptor.
// Beats, not samples/seconds, for startBeat/lengthBeats — same tempo-
// reflows-for-free rationale MidiNoteDescriptor's own comment gives — except
// sourceOffsetSeconds, a trim point WITHIN the source file itself with no
// timeline/tempo meaning of its own. Continuous values, not a grid index —
// free placement (Shift-drag in AudioLoopEditor.tsx) needs that precision
// even though the overlay defaults to snapping. lengthBeats means "the cut"
// uniformly across every stretchMode and never drives the stretch ratio;
// stretchBpm does — "the tempo this clip's cut natively represents," 0.0
// meaning unset/matches project tempo (bypass), not a real BPM value.
// `reversed` mirrors GraphTypes.h's own field: true plays the clip's cut
// back to front. The backend resolves this against a fully time-reversed
// copy of the source buffer (ProjectController::resolveAudioLoopSample), so
// sourceOffsetSeconds keeps meaning "how much of whichever buffer is
// actually playing precedes this point" regardless of direction — see
// AudioLoopEditor.tsx's own changeReversed() for how toggling this keeps the
// same audible window in place instead of jumping to a mirrored offset.
// AudioLoop editor Tier 1 adds per-clip gain/fade/mute: gainDb is [-60, +12]
// with -60 treated as silence, converted to a linear multiplier once on the
// backend (never on the audio thread); fadeInBeats/fadeOutBeats are, like
// startBeat/lengthBeats, in beats rather than seconds, and fadeInCurve/
// fadeOutCurve are the same fixed-midpoint quadratic Bezier tension
// CurveLfoPoint's own `curve` field already establishes (0 = linear); muted
// skips the clip at render without deleting it.
// pitchSemitones transposes in [-24, +24] semitones, cents as the fraction,
// without changing the clip's timing in any stretchMode.
export interface AudioLoopClipDescriptor {
  samplePath: string;
  startBeat: number;
  lengthBeats: number;
  sourceOffsetSeconds: number;
  stretchMode: number;
  stretchBpm: number;
  reversed: boolean;
  pitchSemitones: number;
  gainDb: number;
  fadeInBeats: number;
  fadeInCurve: number;
  fadeOutBeats: number;
  fadeOutCurve: number;
  muted: boolean;
  // Display only. Empty or absent: the file name, and the track's colour.
  name?: string;
  colour?: string;   // "#rrggbb"
}

// AudioLoop — mirrors Source/Graph/GraphTypes.h's AudioLoopTrackDescriptor.
// Array position IS this track's identity — it's what its live output
// port/JUCE bus both key off, same as the array index into
// NodeDescriptor.audioLoopTracks below. AudioLoop editor Tier 1 adds
// per-track mute/solo, persisted as authored; their RESOLUTION into a single
// audibility (mute beats solo) happens on the backend and is not a field
// here.
export interface AudioLoopTrackDescriptor {
  clips: AudioLoopClipDescriptor[];
  muted: boolean;
  soloed: boolean;
  // Display only. Empty or absent: "Track N", and trackColor(index).
  name?: string;
  colour?: string;   // "#rrggbb"
}

// CurveLfo — mirrors Source/Graph/GraphTypes.h's CurveLfoPoint. `x` is this
// point's own position within the single cycle, [0, 1); `y` is bipolar
// [-1, 1]; `curve` bends the segment running from this point to the next
// one (or, for the last point, the closing segment that wraps back to the
// first point one cycle later). It is the automation lanes' own tension,
// [-1, 1], 0 a straight line: see nodes/curveLfoShared.ts evaluateCurve,
// duplicated from Source/Nodes/CurveLfoProcessor.h/.cpp (no shared C++/TS
// schema — see AGENTS.md gotcha #8).
export interface CurveLfoPoint {
  x: number;
  y: number;
  curve: number;
}

// MidiSwitch — mirrors Source/Graph/GraphTypes.h's MidiSwitchRotationStep/
// MidiSwitchInputWeight. A Sequence step's free length, in beats, at
// sixteenth granularity (snapSequenceStepBeats); unused in Trigger mode.
export interface MidiSwitchRotationStep {
  inputPort: number;
  lengthBeats: number;
}

export interface MidiSwitchInputWeight {
  inputPort: number;
  weight: number;
}

// Button Macro - mirrors Source/Graph/GraphTypes.h's ButtonMacroButton. A
// button's identity is just id + user-given name - its own live "down"
// state is never part of the descriptor at all (see
// pressButtonMacroButton in bridge.ts), the same "runtime gesture, not
// document content" split MidiSwitch's activeInput/queuedInput draw
// between persisted/last-known and push-event/live.
export interface ButtonMacroButton {
  id: number;
  name: string;
}

// Resampler node design — mirrors Source/Graph/GraphTypes.h's
// ResamplerSection. Deliberately carries no samplePath — see
// GraphStateSerialization.cpp's Resampler branch and
// ProjectController::exportResamplerSection's own comment for why export/
// convert always resolve a section by (nodeId, index) natively, never a
// raw path handed back from here.
export interface ResamplerSection {
  name: string;
  // This segment's own musical start within the SESSION file it shares with
  // every other segment of the same capture. See GraphTypes.h's own
  // ResamplerSection comment for why one recording pass is one file.
  startSeconds: number;
  lengthBeats: number;
  // The Length this segment was being CUT at, which a partial is shorter
  // than. Sizes the node's waveform canvas; 0 means Free, or a section saved
  // before the field existed, and the node then falls back to rounding
  // lengthBeats up to whole bars.
  nominalLengthBeats: number;
  sourceBpm: number;
  durationSeconds: number;
  // How much valid audio sits in front of startSeconds that a negative Start
  // Offset may reach into — a look-back allowance, not a copied head.
  preRollSeconds: number;
}

// One Drum Kit pad, see DrumKitTraits.cpp's writeDrumKitBridge. `name` is
// the display name (custom name, else file name, else "Pad N");
// `customName` is the user's own, empty when none.
export interface DrumPadInfo {
  index: number;
  name: string;
  customName: string;
  path: string;
  fileName: string;
  missing: boolean;
}

export interface NodeDescriptor {
  id: number;
  kind: NodeKind;
  x: number;
  y: number;
  ports: PortDescriptor[];
  params: ParamDescriptor[];
  // Node grouping — mirrors GraphTypes.h's NodeDescriptor::parentGroupId.
  // Always present, every kind: 0 = lives at the project root. Never
  // 0/undefined-optional the way the plugin/sampler/pianoroll fields below
  // are, since every node has a scope, not just one kind.
  parentGroupId: number;
  // The user-editable label shown on the box, any node kind — empty/absent
  // falls back to a per-kind default in the UI (the node's kind label, or
  // "Group"/"Macro" for those two). Mirrors GraphTypes.h's
  // NodeDescriptor::name; see that field's own comment.
  name?: string;
  // The user's own per-node background accent color, any node kind — set
  // via the canvas context menu's "Color" submenu (ui/src/lib/nodeColor.ts
  // owns the palette and the header-tint/contrast-text math, store.ts's
  // toFlowNode applies it as CSS custom properties on the React Flow node
  // wrapper). A literal hex string ("#rrggbb"), mirrors GraphTypes.h's
  // NodeDescriptor::nodeColor. Absent when no color has been set.
  nodeColor?: string;
  // The node's editor panel view state (grid, snap, tool toggles), any
  // kind: a JSON string the editor owns and the backend never parses.
  // Mirrors GraphTypes.h's NodeDescriptor::editorView. Absent means the
  // editor's own defaults.
  editorView?: string;
  // Overview panel: only present when the node is referenced in the
  // Overview canvas (right-click "Add to Overview" on any node kind — no
  // kind filter, see GraphTypes.h's NodeDescriptor::inOverview). Absent,
  // not present-as-false, when not referenced. overviewX/overviewY are
  // this reference's OWN position inside the Overview canvas — independent
  // of x/y above, so rearranging the graph never disturbs a performance
  // layout and vice versa — meaningless while inOverview is absent/false;
  // see BridgeModule::nodeDescriptorToVar's Overview branch.
  inOverview?: boolean;
  overviewX?: number;
  overviewY?: number;
  // Only present when kind === "plugin" — see BridgeModule::nodeDescriptorToVar.
  // Empty on a freshly-added, not-yet-picked node (the palette's "Plugin"
  // entry) — PluginDeviceNode.tsx's empty-state check is `!data.pluginIdentifier`.
  pluginIdentifier?: string;
  pluginName?: string;
  pluginVendor?: string;
  pluginFormat?: "VST3" | "AU" | "CLAP";
  // M9, §5.3/§8: true if this node runs its plugin out-of-process
  // (ProjectController::loadPluginSandboxed). `crashed` is only ever
  // meaningful when `sandboxed` is true — see MainComponent::
  // nodeDescriptorToVar.
  sandboxed?: boolean;
  crashed?: boolean;
  // Parallel graph render: this plugin only ever renders on the audio
  // thread, never a worker (NodeDescriptor::audioThreadOnly). Absent = off.
  audioThreadOnly?: boolean;
  // Subgraph freeze (NodeDescriptor::frozenBy). Present on every member of
  // a frozen set and names its target; the target names itself. A frozen
  // node is locked until the set is unfrozen. Absent = not frozen.
  frozenBy?: number;
  // On the freeze target only. startBar counts from 1. `missing` means the
  // rendered file is gone, so the set plays silence until unfrozen.
  freeze?: FreezeInfo;
  // M11: only present when the plugin declares more than its main input
  // bus — see BridgeModule::nodeDescriptorToVar's plugin branch.
  pluginInputBuses?: PluginBusDescriptor[];
  // Only present when kind === "pianoroll", "sequencer", or "midiRecorder"
  // — see BridgeModule::nodeDescriptorToVar's shared branch for all three.
  // For a "sequencer" node a note's pitch is 60 (C3) + the step's own
  // semitone offset (-36..+36), and
  // lengthBeats is that step's own Decay (gate length), not an
  // independently-authored note length — see SequencerNode.tsx. For a
  // "midiRecorder" node this is the most recently committed take (empty
  // before any take is recorded) — see MidiRecorderNode.tsx.
  notes?: MidiNoteDescriptor[];
  patternLengthBeats?: number;
  // Only present when kind === "curveLfo" or "saturation": the drawn LFO
  // waveform, or Saturation's Custom transfer curve (x 0..1 is shaper input
  // -1..+1, first point at x 0, last at x 1, never wraps). See each kind's
  // writeBridgeState hook.
  curvePoints?: CurveLfoPoint[];
  // Only present when kind === "oscillator" — the single-cycle shape drawn
  // for the "Custom" waveform choice. Same CurveLfoPoint shape as
  // curvePoints; see GraphStateSerialization.cpp's Oscillator branch and
  // Source/Graph/GraphTypes.h's NodeDescriptor::oscillatorWaveform.
  oscillatorWaveform?: CurveLfoPoint[];
  // Only present when kind === "sampler" or "granular" — see MainComponent::
  // nodeDescriptorToVar's Sampler branch. Empty on a freshly-added,
  // not-yet-loaded node — SamplerNode.tsx's empty-state check is
  // `!data.sampleFileName`.
  samplePath?: string;
  sampleFileName?: string;
  // Only present when kind === "drumKit": all 16 pads, index i answering
  // MIDI note 36 + i. See DrumKitTraits.cpp's writeDrumKitBridge and
  // GraphTypes.h's DrumPadDescriptor.
  drumPads?: DrumPadInfo[];
  // Only present when kind === "pianoInput" — see GraphStateSerialization.cpp.
  // Empty on a freshly-added node with no device chosen yet. Only
  // midiInputDeviceId is authoritative; midiInputDeviceName is a display
  // label captured when the id was set (so a since-unplugged device can
  // still be named).
  midiInputDeviceId?: string;
  midiInputDeviceName?: string;
  // Only present when kind === "midiOutput", same contract as the two above.
  midiOutputDeviceId?: string;
  midiOutputDeviceName?: string;
  // Only present when kind === "midiSwitch" or kind === "audioSwitch" —
  // see BridgeModule::nodeDescriptorToVar's MidiSwitch/AudioSwitch
  // branches and GraphTypes.h's NodeKind::MidiSwitch/AudioSwitch. Both
  // kinds serialize onto these same generic wire keys (a node instance
  // only ever populates one kind's fields — see NodeTraitsSupport.h's
  // writeSwitchBridgeState comment). Mode/grid-
  // division ride as ordinary params instead (see the "mode"/"grid"
  // ParamDescriptors on every MidiSwitch/AudioSwitch node's params list)
  // — these are the structured per-input fields a param can't represent.
  // activeInput/queuedInput here are the last *persisted* values (what a
  // reload restores); the live, block-accurate values come from the
  // midi-switch-update/audio-switch-update push event instead (see
  // store.ts's midiSwitchState/audioSwitchState slices) since they can
  // move every block under Sequence/Random — same "descriptor is
  // authored/last-saved, a push event is live" split ppqPosition/
  // lfoPhases already establish.
  activeInput?: number;
  queuedInput?: number;
  rotation?: MidiSwitchRotationStep[];
  weights?: MidiSwitchInputWeight[];
  // Only present when kind === "audioLoop" — see MainComponent::
  // nodeDescriptorToVar's AudioLoop branch. Array order is track identity —
  // see AudioLoopTrackDescriptor's own comment. Loop Mode/Trigger Mode ride
  // as ordinary stepped params instead (find by AudioLoopProcessor's
  // loopModeParamId/triggerModeParamId, same as MidiSwitch's mode above),
  // not fields here — this only holds the structured per-track/per-clip
  // data a knob can't represent.
  audioLoopTracks?: AudioLoopTrackDescriptor[];
  audioLoopLengthBeats?: number;
  // Only present when kind === "buttonMacro" - see MainComponent::
  // nodeDescriptorToVar's ButtonMacro branch and ButtonMacroButton's own
  // comment. Array order is declaration order, but a button's own `id` (not
  // its array position) is its stable identity - unlike a Macro knob's
  // dense/positional ids, a button's id is never renumbered when a sibling
  // is removed.
  buttonMacroButtons?: ButtonMacroButton[];
  // Only present when kind === "resampler" — see GraphStateSerialization.cpp's
  // Resampler branch. Array order is recording order. Section choice COUNT
  // (for Prev/Next bounds) is derived from the "Section" param's own
  // rangeStart/rangeEnd instead of a separate field — see that param's
  // ParamDescriptor entry in `params` above (find by name === "Section").
  // -1 means nothing selected yet (a freshly-created node with no captures).
  resamplerSections?: ResamplerSection[];
  resamplerSelectedSection?: number;
  // Only present on a tunnelIn/tunnelOut: the channel linking it to every
  // other tunnel of the same name. Empty means unlinked. The channel's
  // signal kind is the node's single port's own kind.
  tunnelChannel?: string;
  // Only present when kind === "note"; see MainComponent::
  // nodeDescriptorToVar's Note branch and GraphTypes.h's NodeDescriptor::
  // noteText/noteFontSize/noteColor/noteWidth/noteHeight. noteColor is a KEY
  // (e.g. "amber"), not a color value: NoteNode.tsx owns the key -> real
  // --loom-color-* token mapping, falling back to "neutral" for an unknown
  // key; see the design spec's "Color is a token key" section
  // (the removed spec 2026-08-28-note-node-design (git history)). Width/height
  // are the user's own NodeResizer resize, independent of x/y the same way
  // AudioLoopClipDescriptor's own sourceOffsetSeconds comment explains for
  // a different field.
  noteText?: string;
  noteFontSize?: number;
  noteColor?: string;
  noteWidth?: number;
  noteHeight?: number;
  // Only present when kind === "meter"; see MainComponent::
  // nodeDescriptorToVar's Meter branch and GraphTypes.h's NodeDescriptor::
  // meterWidth/meterHeight. Mirrors noteWidth/noteHeight's own contract.
  meterWidth?: number;
  meterHeight?: number;
  // Only present when kind === "pianoroll"; see NodeDescriptor::pianoRollWidth
  // in GraphTypes.h. The size follows meterWidth/meterHeight's contract. The
  // scroll is the note grid's own pixel offset: saved, never an undo step.
  pianoRollWidth?: number;
  pianoRollHeight?: number;
  pianoRollScrollX?: number;
  pianoRollScrollY?: number;
  // Piano Roll v2: CC, pitch-bend and mod lanes (GraphTypes.h PianoRollLane).
  pianoRollLanes?: PianoRollLane[];
  // @xyflow/react's Node<NodeData> constrains NodeData to Record<string,
  // unknown> — a plain interface doesn't structurally satisfy that without
  // an explicit index signature, even though every field here already is
  // one. Required for Node<NodeDescriptor> (see store.ts) to type-check.
  [key: string]: unknown;
}

export interface EdgeDescriptor {
  id: number;
  fromNode: number;
  fromPort: number;
  toNode: number;
  toPort: number;
  // Modulation system — meaningful only when this edge's source port is a
  // Control port (see GraphTypes.h's Edge::amount). Bipolar depth, as a
  // fraction of the target param's own range; 0 (inert) for every other
  // edge kind and for a freshly-connected modulation edge.
  amount: number;
  // Modulation system — meaningful only alongside `amount` above (see
  // GraphTypes.h's Edge::unipolar). False (bipolar, the default) means the
  // modulator's own [-1,1] output is used as-is; true (unipolar) remaps it
  // to [0,1] first, so the edge only ever pushes its target away from base
  // in one direction.
  unipolar: boolean;
  // @xyflow/react's Edge<EdgeData> constrains EdgeData to Record<string,
  // unknown> — same reason NodeDescriptor carries this, see its own comment.
  // Required for store.ts's LoomEdge = Edge<EdgeDescriptor> to type-check.
  [key: string]: unknown;
}

export interface GraphState {
  nodes: NodeDescriptor[];
  edges: EdgeDescriptor[];
  canUndo: boolean;
  canRedo: boolean;
  tempo: number;   // M10 — project-wide BPM, see TransportState.h
  // Transport play/stop state — see TransportState.h. Not persisted; a
  // reloaded project always comes back as `true`.
  isPlaying: boolean;
}

// GraphState minus nodes/edges — see store.ts's syncState() for which edits
// use this cheaper endpoint instead of a full refresh()/getGraphState().
export type SyncState = Pick<GraphState, "canUndo" | "canRedo" | "tempo" | "isPlaying">;

// SyncState plus the one edge a fresh connectEdge() call just created — see
// store.ts's onConnect(), which patches its local edges array with `edge`
// instead of following connectEdge() with a full refresh(). null when the
// given edgeId no longer exists (shouldn't happen in the normal onConnect()
// flow, but connectEdge()'s own id is trusted no further than this).
export type EdgeSyncState = SyncState & { edge: EdgeDescriptor };

// Backs removeNode/duplicateNodes/createGroup — see
// BridgeModule::graphDeltaToVar's own comment. Some mutations have a net
// topology effect the frontend doesn't fully know ahead of time (a Group's
// recursive removeNode, duplicateNodes' internally reconnected edges,
// createGroup's boundary-edge rewiring): rather than the frontend
// re-implementing that cascade logic to patch local state, the backend
// diffs the graph's own before/after shape and reports exactly what
// changed — full descriptors for anything new, ids only for anything
// removed, and (id, newParentGroupId) pairs for any survivor whose parent
// changed (ungroupNode's member promotion). null on bad args. See
// store.ts's onNodesDelete/duplicateNodes/groupSelection, its callers.
// `updatedNodes` are survivors the mutation edited in place: ungroupNode
// and convertResamplerToSampler's replace mode send every ancestor Group,
// whose exposed-param mirror knobs the removal may have dropped.
export type GraphDelta = SyncState & {
  addedNodes: NodeDescriptor[];
  updatedNodes: NodeDescriptor[];
  addedEdges: EdgeDescriptor[];
  removedNodeIds: number[];
  removedEdgeIds: number[];
  reparented: { id: number; parentGroupId: number }[];
};

// One node edited in place (graphwire::nodePatchToVar): a Clips/Mixer/Macro
// input added or removed, a sample loaded, a plugin bus toggled, ...
// `node` replaces the frontend's copy, and so does each of `extraNodes` (any
// other node the edit changed, e.g. the parent Group of exposeGroupParam).
// `edges` is every current edge touching those nodes, so a wire re-pointed
// in place (same id, new port, as a Mixer input removal does) comes back
// too. removedEdgeIds are the wires that edit dropped. False when refused.
export type NodePatch = SyncState & {
  node: NodeDescriptor;
  extraNodes: NodeDescriptor[];
  edges: EdgeDescriptor[];
  removedEdgeIds: number[];
};

// addGroupPort: the I/O node plus its parent Group, and the new port's id.
export type AddGroupPortResult = NodePatch & { portId: number };

// stop(): `changed` is true when a take landed (node descriptors or the
// arrangement). `patch` covers every node stop() edited, null when it
// edited none (an automation or switch take only touches the arrangement).
export interface StopResult {
  changed: boolean;
  patch: NodePatch | null;
}

// duplicateNodes' own delta, plus the new ids in request order (an
// unknown/failed source is simply omitted) — kept alongside addedNodes so
// store.ts's duplicateNodes() can re-select exactly the new nodes without
// re-deriving that order from addedNodes' own unordered array.
export type DuplicateNodesResult = GraphDelta & { newNodeIds: number[] };

// addNode's own delta (addedNodes carries the one new node's full
// descriptor), plus its id — so store.ts's addNodeAt() patches local state
// via applyGraphDelta() instead of a full getGraphState() refetch, which is
// seconds of frozen UI per palette drop on a heavy-plugin graph. Degrades to
// a bare `0` (falsy, no newNodeId) on unknown kind / bad args.
export type AddNodeResult = GraphDelta & { newNodeId: number };

// createGroup's own delta, plus the new Group's own id (which addedNodes
// entry to select) — null (not just an empty delta) if createGroup() itself
// failed (empty/unknown memberIds).
export type CreateGroupResult = GraphDelta & { groupId: number };

// Pushed from C++ via emitEventIfBrowserIsVisible (§6.1, M5) — see
// PluginBridge::pushPluginGuiStateEvent / ::timerCallback.
export interface PluginGuiStateEvent {
  nodeId: number;
  visible: boolean;
}

export interface ParamChangedEvent {
  nodeId: number;
  paramId: number;
  value: number;
}

// Pushed from C++ via emitEventIfBrowserIsVisible (§6.1, M9) — see
// ProjectController::syncPluginCrashState / MainComponent::
// pushPluginCrashedEvent.
export interface PluginCrashedEvent {
  nodeId: number;
  crashed: boolean;
}

export interface PluginLoadResult {
  id: number;    // 0 on failure/cancel
  error: string;
  // instantiatePlugin only, on success: the loaded node's NodePatch.
  patch?: NodePatch;
}

// §8, M10 polish — one entry in the background folder sweep's in-memory
// catalogue (PluginBridge::handleGetAvailablePlugins). `id` is the
// plugin's file path — pass it straight back to instantiatePlugin()
// unchanged, same as NodeDescriptor.pluginIdentifier once loaded.
// Favorites: true once the user has starred this plugin in the picker — see
// bridge.setPluginFavorite. getAvailablePlugins() already sorts favorites
// first (PluginBridge::handleGetAvailablePlugins), so the picker never
// needs to re-sort this list itself, only render the flag.
export interface AvailablePluginDescriptor {
  id: string;
  name: string;
  vendor: string;
  format: "VST3" | "CLAP";
  favorite: boolean;
}

// Pushed from C++ during/at the end of a PluginDirectoryScanner sweep — see
// PluginBridge::pushPluginScanProgressEvent.
export interface PluginScanProgressEvent {
  scanning: boolean;
  found: number;
}

// getGeneralSettings() / setGeneralSettings()'s shape — the Settings panel's
// "General" tab. defaultTempo only ever takes effect for a brand new
// project (see MainComponent's constructor) — it never touches the
// currently-open project's own live tempo. autosaveEnabled/
// autosaveIntervalMinutes back ProjectBridge::maybeAutosave, which silently
// no-ops until a project has actually been saved/opened this session (see
// ProjectController::getCurrentProjectFile's own comment). debugLoggingEnabled
// gates whether loom.log gets written at all (DebugLogging.h) — on by
// default, takes effect immediately, no restart needed.
export interface GeneralSettings {
  defaultTempo: number;
  autosaveEnabled: boolean;
  autosaveIntervalMinutes: number;
  // Polarity a new modulation cable starts at. Existing cables are untouched.
  defaultModulationUnipolar: boolean;
  debugLoggingEnabled: boolean;
  // Whether the canvas shows DebugOverlay.tsx's readout above the minimap.
  // Persisted alongside debugLoggingEnabled, but unrelated to it: this one
  // writes nothing to disk and costs nothing while off.
  debugInfoEnabled: boolean;
  // Parallel graph render's hidden fallback: render through JUCE's own
  // single-threaded graph renderer. Only offered while debugInfoEnabled.
  legacyGraphRendererEnabled: boolean;
  // Switch Windows to the High Performance power plan while Loom is open.
  highPerformancePowerPlanEnabled: boolean;
  // Register Loom as the .loomproj handler (per-user) so a double-click in
  // Explorer opens the project. See Source/App/FileAssociation.h.
  fileAssociationEnabled: boolean;
}

// getVisualSettings() / setVisualSettings()'s shape: Settings > Visual.
// pageZoom scales the whole UI through the WebView2 controller (1 = 100%,
// clamped to [PAGE_ZOOM_MIN, PAGE_ZOOM_MAX] server-side, see
// AppSettings::setPageZoom). canvasGridVisible draws the dot grid behind the
// main canvas and the Overview. minimapVisible is the canvas minimap
// toggle. signalFieldEnabled turns the canvas Signal Field background on
// or off. stillWhenZoomedOut stops the live node visuals below a zoom-out
// threshold (live/overlay/LiveOverlay.ts). accentHue is the OKLCH hue of
// the accent color (lib/theme.ts), wrapped to [0, 360) server-side. All six
// persist in AppSettings.
export interface VisualSettings {
  pageZoom: number;
  canvasGridVisible: boolean;
  minimapVisible: boolean;
  signalFieldEnabled: boolean;
  stillWhenZoomedOut: boolean;
  accentHue: number;
}

export const PAGE_ZOOM_MIN = 0.5;
export const PAGE_ZOOM_MAX = 2;
// The steps Ctrl+plus/minus walk and the Settings dropdown offers, the same
// ladder a Chromium browser uses.
export const PAGE_ZOOM_STEPS = [0.5, 0.67, 0.75, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2];

// Pushed from C++ after a double-clicked .loomproj load attempt — see
// ProjectBridge::loadProjectFromShellFile.
export interface ProjectOpenedEvent {
  ok: boolean;
  fileName: string;
}

// Pushed from C++ when a double-clicked .loomproj arrives while the open
// project has unsaved changes — see ProjectBridge::openProjectFileFromShell.
// Answer with resolvePendingProjectOpen().
export interface ProjectOpenRequestEvent {
  fileName: string;
}

// getDebugStats()'s shape — the native half of the debug-info overlay
// (DebugOverlay.tsx), polled only while that overlay is mounted. Latencies
// are in samples, not ms, exactly as the device/graph report them; the
// overlay converts using sampleRate. audioCpuLoad is JUCE's own rolling
// 0..1 estimate where 1.0 means the audio callback used its whole budget.
export interface DebugStats {
  audioDeviceOpen: boolean;
  audioDeviceName: string;
  sampleRate: number;
  bufferSize: number;
  outputLatencySamples: number;
  inputLatencySamples: number;
  audioCpuLoad: number;
  xruns: number;
  // Slowest audio callback of the last ~2s, as a fraction of its buffer's
  // duration (1 = took as long as the audio it made), and every callback
  // since launch that overran its buffer outright (LoomAudioEngine).
  worstCallbackLoad: number;
  callbackOverruns: number;
  modulationBlockSize: number;
  nodeCount: number;
  edgeCount: number;
  pluginNodeCount: number;
  graphLatencySamples: number;
  // Parallel graph render, since the previous poll: render threads (audio
  // thread included), each thread's busy share of wall time (0..1), the
  // parallel efficiency of parallel passes (0..1, -1 when none ran), and
  // serial versus parallel pass counts. passWorkUs is the moving average of
  // one pass's summed task time; parallelism is total task cost over the
  // critical path's. renderEngine "juce" is the hidden legacy fallback.
  renderThreads: number;
  renderEngine: "loom" | "juce";
  renderThreadBusy: number[];
  renderParallelEfficiency: number;
  renderSerialPasses: number;
  renderParallelPasses: number;
  renderPassWorkUs: number;
  renderParallelism: number;
  // The 30Hz message-thread push loop's own cost: last tick's total, the
  // measured gap between the last two ticks (~33ms when healthy, much more
  // when something else blocked the message thread), and the single
  // slowest section of that tick — see MainComponent::timerCallback.
  uiTickMs: number;
  uiTickGapMs: number;
  uiTickSlowestMs: number;
  uiTickSlowestSection: string;
}

// Audio output/driver settings — the Settings panel's "Audio" section.
// getAudioDeviceOptions() catalogue: driver types this build/machine has
// (WASAPI/DirectSound/ASIO/...), and, for whichever type is currently
// selected, its output/input device names and available sample
// rates/buffer sizes (JUCE only knows these for the *active* type — see
// SettingsBridge::handleGetAudioDeviceOptions).
export interface AudioDeviceOptions {
  deviceTypes: string[];
  currentType: string;
  outputDeviceNames: string[];
  inputDeviceNames: string[];
  sampleRates: number[];
  bufferSizes: number[];
  // Fixed catalogue for the "Modulation block" select (see
  // SettingsBridge::handleGetAudioDeviceOptions). 0 renders as "Off (buffer size)".
  modulationBlockSizes: number[];
  // Audio threads select: what Auto resolves to on this machine, and the
  // highest fixed count offered (the logical core count).
  autoAudioThreads: number;
  maxAudioThreads: number;
}

// getAudioDeviceSettings() / setAudioDeviceSettings()'s shape — the live,
// actually-open device setup, not just what AppSettings has persisted.
// isOpen false means no device is currently open (e.g. the persisted choice
// failed to reconnect at launch); sampleRate/bufferSize still reflect
// whatever's configured in that case.
export interface AudioDeviceSettings {
  deviceType: string;
  outputDeviceName: string;
  inputDeviceName: string;
  sampleRate: number;
  bufferSize: number;
  // The LoomAudioEngine sub-block size in samples; 0 means off. Persisted
  // in AppSettings, applied live with no device restart.
  modulationBlockSize: number;
  // Parallel graph render threads, the audio thread included: 0 = Auto,
  // 1 = Off, 2..maxAudioThreads fixed. Persisted, applied live.
  audioThreads: number;
  isOpen: boolean;
  // The open input device's channel names, in the order Hardware Input
  // nodes number them (HardwareInputBus). Empty with no input device.
  inputChannelNames: string[];
  // latency-compensation pass: AudioProcessorGraph's own current rolled-up
  // total latency in samples, informational only (see SettingsBridge.cpp's
  // handleGetAudioDeviceSettings comment).
  graphLatencySamples: number;
}

// M-MIDI.2: MIDI input device selection — the Settings panel's "MIDI"
// section. getMidiDeviceOptions()'s shape: every juce::MidiDeviceInfo this
// machine currently offers (identifier + display name), plus whichever
// identifier is presently open (empty string means none). Unlike audio,
// there is no separate "options catalogue" vs. "live settings" split — a
// MIDI input device has no sample rate/buffer size to configure, just a
// single on/off choice, so one shape covers both (see MainComponent::
// handleGetMidiDeviceOptions).
export interface MidiDeviceOptions {
  devices: { identifier: string; name: string }[];
  openIdentifier: string;
  // M-MIDI.11: the identifier the backend is currently trying to keep open,
  // surviving a hot-unplug — unlike openIdentifier above, which clears the
  // instant the hardware disappears. openIdentifier empty while this is
  // non-empty means "temporarily disconnected, will auto-reopen" rather
  // than "nothing selected" — the disconnected device won't appear in
  // `devices` either, so the UI has only this raw identifier to show, not
  // its display name. Empty only when nothing has ever been requested, or
  // after an explicit "None" close. See MidiControllerHub::
  // getDesiredDeviceIdentifier's own comment.
  desiredIdentifier: string;
  // juce::MidiOutput's device list, for MIDI Output nodes. Settings ignores it.
  outputDevices: { identifier: string; name: string }[];
}

// M-MIDI.3/M-MIDI.5/M-MIDI.9: MIDI Learn — mirrors Source/Midi/
// MidiMappingManager.h's MidiMapping struct, minus `invert` (still an
// unscoped gap — see that file's own comment) and `relativeAccumulated`
// (runtime-only server-side state, never sent to the frontend). Nothing
// here is persisted yet (M-MIDI.6) — nodeDescriptorToVar has no awareness
// of this at all, deliberately, since a mapping isn't part of the graph.
export type MidiMappingMessageType = "controllerChange" | "noteOn" | "noteOff" | "pitchBend";

// M-MIDI.9: mirrors MidiTakeoverMode (MidiMappingManager.h) — see that
// enum's own comment for what each mode actually does. Only meaningful for
// a STEPPED/boolean target's mapping (MidiPanel.tsx's takeover selector);
// a continuous target's mapping still carries this field (backend default:
// "jump") but nothing reads it, since M-MIDI.5's additive-modulation path
// has no absolute jump to reconcile.
export type MidiTakeoverMode = "jump" | "pickup" | "scale";

// Post-M-MIDI.11 addition: mirrors MidiMappingTargetKind (MidiMappingManager.h)
// — "param" is every mapping that predates this field (targetNodeId +
// targetParamId); "switchInput" is a MidiSwitch/AudioSwitch node's own
// per-input select button (targetNodeId + targetPortId instead — see
// MidiMapping.targetPortId below). Which begin* bridge call started the
// learn session decides this server-side; nothing on the frontend sets it
// directly.
// Button Macro addition: "buttonMacro" is a third target shape - a Button
// Macro node's own per-button press gesture (targetNodeId + targetPortId,
// the button's Control Out port id - see MidiMapping.targetPortId below).
// Unlike "switchInput", a captured buttonMacro mapping is always forced
// `momentary: true` server-side (see MidiMappingManager.h's own comment) -
// MidiPanel.tsx never shows a "Mom" toggle for one, it's simply always on.
export type MidiMappingTargetKind = "param" | "switchInput" | "buttonMacro";

export interface MidiMapping {
  id: number;
  deviceIdentifier: string;
  channel: number;
  messageType: MidiMappingMessageType;
  number: number;
  targetNodeId: number;
  targetParamId: number;
  // Post-M-MIDI.11 addition: see MidiMappingTargetKind's own comment.
  targetKind: MidiMappingTargetKind;
  // Meaningful only when targetKind is "switchInput" — the switchable
  // input port id (MidiSwitchInputRow/AudioSwitchInputRow's own port.id)
  // this mapping selects when it fires. 0 when targetKind is "param".
  targetPortId: number;
  // M-MIDI.5: the yellow depth sub-knob's own read/write target — see
  // ParamKnob's MidiMappingAmountRow. Meaningful only for a CONTINUOUS
  // (non-stepped) target; a stepped/boolean target's mapping still carries
  // these fields (backend default: amount 0, unipolar false) but the knob
  // never renders for one — see MidiMappingManager.h's own comment on why
  // ModulationRouter can never target a stepped param.
  amount: number;
  unipolar: boolean;
  // M-MIDI.9: see MidiTakeoverMode's own comment above. Ignored entirely
  // when `relative` below is true — a relative encoder has no absolute
  // position to reconcile in the first place.
  takeoverMode: MidiTakeoverMode;
  // M-MIDI.9: true only for a controllerChange mapping manually flagged
  // (MidiPanel.tsx's "Rel" toggle) as an endless/relative encoder rather
  // than an absolute knob/fader — MIDI Learn captures the identical CC
  // message either way, so this can never be auto-detected from capture
  // alone. Meaningless for noteOn/noteOff/pitchBend mappings.
  relative: boolean;
  // M-MIDI.10: true only for a noteOn/noteOff mapping manually flagged
  // (MidiPanel.tsx's "Mom" toggle) as a momentary/pad control — active
  // while held, inactive on release — rather than a single-press jump.
  // Also makes takeoverMode above moot, same reasoning as `relative`.
  // Meaningless for controllerChange/pitchBend mappings.
  momentary: boolean;
}

// Pushed at ~30Hz via bridge.onMidiLearnState — see MainComponent::
// pushMidiLearnStateEvent. targetNodeId/targetParamId are only present
// while active is true.
export interface MidiLearnStateEvent {
  active: boolean;
  targetNodeId?: number;
  targetParamId?: number;
  // Post-M-MIDI.11 addition: see MidiMapping.targetKind/targetPortId's own
  // comments — only present while active is true, same as targetNodeId/
  // targetParamId above.
  targetKind?: MidiMappingTargetKind;
  targetPortId?: number;
  // M-MIDI.7: only present for a re-learn (the mapping panel's per-row
  // "Relearn" button) — which existing mapping's source is being rebound,
  // distinct from a brand-new-mapping capture (startMidiLearn), which never
  // sets this.
  relearnMappingId?: number;
  // M-MIDI.11: present only right after a capture/re-learn attempt was
  // BLOCKED (not completed) because its source already belongs to another
  // mapping — the id of that existing mapping. Meaningful precisely when
  // `active` just went back to false with no corresponding change in
  // midiMappings — cleared by the backend the moment the next learn session
  // starts, not on any timer.
  conflictMappingId?: number;
}

// M-MIDI.8: pushed at ~30Hz via bridge.onMidiControllerUpdate — see
// MidiBridge::pushMidiControllerUpdateEvent. `active` reflects any
// incoming controller message, held true for a short fixed window after the
// most recent one (backend's midiActivityHoldTicks) rather than only the
// exact tick it arrived on — unlike MidiLearnStateEvent above, this fires
// regardless of whether a MIDI Learn session is in progress. Drives the
// toolbar MIDI button's activity LED (TransportBar.tsx's MidiPanelButton).
export interface MidiControllerUpdateEvent {
  active: boolean;
}

// What a browsed file can become on the canvas — FileBrowserKind in
// Source/App/FileBrowserListing.h.
export type FileBrowserKind = "folder" | "audio" | "midi" | "project" | "preset";

// One entry in a real-time directory listing for the Files tab and the
// Sampler node's picker (FilesBridge::handleListFileFolder) — either a
// subfolder or a file. Fetched on demand, never pre-scanned. `path` is what
// listFileFolder() (to read a folder) and the drop paths take.
export interface FileBrowserEntry {
  name: string;
  path: string;
  isDirectory: boolean;
  kind: FileBrowserKind;
  // Favorites: true once the user has starred this exact path (file or
  // folder) — see bridge.setFileFavorite. Always false on the virtual
  // "Favorites" folder entry itself (isFavoritesFolder below): that entry
  // isn't a real path, so it can't be starred.
  isFavorite: boolean;
  // Only true on the one synthetic entry MainComponent::
  // handleListFileFolder prepends to the picker's root listing (its own
  // `path` is an internal sentinel, never a real filesystem path) — lets
  // SamplePicker render it distinctly (no star toggle, since there's
  // nothing real to star/unstar) without hand-matching that sentinel
  // itself. Absent (not false) on every real entry.
  isFavoritesFolder?: boolean;
  // Only true on the always-pinned "Records" root entry: the real folder
  // every Recorder/Mixer take, Resampler session and AudioLoop slice is
  // written to (ProjectController::recordingsFolderForCurrentProject).
  // Unlike Favorites its `path` is a real directory. Absent elsewhere.
  isRecordsFolder?: boolean;
  // Only on a preset file: a group preset rather than a single-node one,
  // which decides how the drop restores it.
  presetIsGroup?: boolean;
}

// bridge.searchFiles' reply. `cancelled` means a newer search replaced this
// one and its entries are partial, ignore it.
export interface FileSearchResult {
  entries: FileBrowserEntry[];
  truncated: boolean;
  cancelled: boolean;
}

// Help > About, from WindowBridge::handleGetAppInfo. hasNotices: the
// installer or portable zip put THIRD_PARTY_NOTICES.txt next to Loom.exe.
export interface AppInfo {
  version: string;
  copyright: string;
  sourceUrl: string;
  hasNotices: boolean;
}

// WindowBridge::handleOpenAppLink's fixed targets.
export type AppLinkTarget = "source" | "releases" | "license" | "notices";

// One node of a .loomproj on disk — Source/App/ProjectFileContents.h. `id`
// only means something alongside that file's path. `name` is empty for a
// node never renamed. parentGroupId is 0 at the project root.
export interface ProjectContentItem {
  id: number;
  parentGroupId: number;
  kind: NodeKind;
  name: string;
  pluginName: string;
}

// One saved node preset, as listed by bridge.listPresets() and shown in a
// Palette entry's disclosure list — mirrors Source/App/PresetListing.h's
// PresetEntry exactly. `name` is the preset's own display name (its file's
// root "name" property — the sole source of truth, see PresetListing.h's
// own comment); `path` is what renamePreset()/deletePreset()/
// addNodeFromPreset() all take, and stays valid for the file's whole
// lifetime — a rename never changes it.
export interface PresetEntry {
  name: string;
  path: string;
}

// M10 polish — pushed at ~30Hz from TransportBridge::pushTransportPositionEvent
// (§6.1's "playhead" event). Beats elapsed since the transport last started
// from zero (launch, or the most recent Stop — see TransportState.h),
// monotonically increasing while playing and frozen while stopped, never
// wrapped to any one node's pattern length — each PianoRollNode derives its
// own highlighted step via `ppqPosition % patternLengthBeats`, the same
// arithmetic PianoRollProcessor::processBlock uses on the audio thread.
//
// timeInSeconds is the real-time counterpart, added by the elapsed-time
// readout pass: TransportState::getPosition() derives it straight from the
// sample clock (elapsed samples / sample rate), not from ppqPosition/tempo
// division, so — unlike a frontend-computed ppqPosition/tempo value would —
// it stays exactly correct even across a live tempo change mid-playback.
// Same zero-at-launch-or-last-Stop reset semantics as ppqPosition.
export interface TransportPositionEvent {
  ppqPosition: number;
  timeInSeconds: number;
}

/** Pushed when the transport stopped by itself (end of song). See BridgeContext::pushTransportState. */
export interface TransportStateEvent {
  isPlaying: boolean;
}

// --- Arrangement panel ---------------------------------------------------
// Hand-synced with Source/Arrangement/ArrangementTypes.h and the JSON shape
// in Source/Arrangement/ArrangementJson.h. Beats everywhere, 4/4 bars.

export type ArrangementSegmentKind = "input" | "off" | "auto";

/** A free clip on a lane: what its switch does over [start, start + length). Gaps between clips are Off. */
export interface ArrangementClip {
  id: number;                  // unique across clips and markers, never reused
  name: string;                // may be empty: the panel then shows the value alone
  colour: string;              // "#rrggbb", picked from the node color palette or custom
  start: number;               // beats
  length: number;              // beats
  kind: ArrangementSegmentKind; // switch lanes only
  port: number;                // input port id, only meaningful for "input"
  points: ArrangementAutomationPoint[]; // automation lanes only, sorted, at least one
}

/** One point of an automation clip's curve. Mirrors ArrangementAutomationPoint. */
export interface ArrangementAutomationPoint {
  offset: number;              // beats from the clip start, [0, length]
  value: number;               // [0, 1] fraction of the knob's sweep
  tension: number;             // [-1, 1], bends the segment that starts here
}

/**
 * "switch": one MidiSwitch/AudioSwitch, clips say what it does, gaps are Off.
 * "automation": one knob, clips carry a curve, gaps keep the knob's value.
 * "audioLoop": one AudioLoop node, no clips of its own: the panel shows the
 * node's tracks and edits the node's clips. The lane puts the node in
 * arrangement mode (clips play once at their song position).
 * "pianoRoll": one PianoRoll node, the same shape: no clips, the panel edits
 * the node's notes, and the lane puts the node in arrangement mode (every
 * note plays once at its song beat, no pattern loop).
 */
export type ArrangementLaneKind = "switch" | "automation" | "audioLoop" | "pianoRoll";

export interface ArrangementLane {
  kind: ArrangementLaneKind;
  nodeId: number;
  paramId: number;             // automation lanes only
  clips: ArrangementClip[];    // sorted by start, never overlapping; always empty on an audioLoop or pianoRoll lane
  // Panel display only. height 0 means the kind's default (per track on an
  // audioLoop lane); collapsing
  // keeps height so expanding restores it.
  height: number;
  collapsed: boolean;
  colour: string;              // "#rrggbb", drawn at random on add; new clips start with it
}

/** A named song landmark. Purely visual: no effect on playback. */
export interface ArrangementMarker {
  id: number;
  name: string;
  colour: string;              // "#rrggbb"
  start: number;               // beats
}

/**
 * A point on the tempo lane. Beat 0 is always the project tempo (the
 * toolbar BPM), so a point sits after it. `ramp` shapes the stretch that
 * ends here: false holds the previous tempo and jumps at this point, true
 * glides linearly in beats from the previous point. Mirrors TempoPoint
 * (TempoMap.h) / ArrangementTempoPoint.
 */
export interface ArrangementTempoPoint {
  id: number;
  start: number;               // beats, > 0
  bpm: number;
  ramp: boolean;
}

/** A time signature change at the start of bar `bar` (0-based, > 0): numerator/denominator. */
export interface ArrangementMeterChange {
  id: number;
  bar: number;
  numerator: number;
  denominator: number;       // 2, 4, 8 or 16
}

export interface Arrangement {
  lanes: ArrangementLane[];    // lane order
  markers: ArrangementMarker[];
  tempoPoints: ArrangementTempoPoint[];   // sorted, played only with a song and Live off
  beatsPerBar: number;                    // bar 1's numerator
  beatUnit: number;                       // bar 1's denominator: 2, 4, 8 or 16. Beats stay quarter notes.
  meterChanges: ArrangementMeterChange[]; // sorted by bar
  // Panel display only: both rows stay hidden until the toolbar's BPM or
  // Sig field adds them. The backend forces a row shown while it holds data.
  tempoLaneShown: boolean;
  meterRowShown: boolean;
  songEnd: number;            // beats; 0 = no song (no auto-stop, no lane following)
  loopEnabled: boolean;
  loopStart: number;
  loopEnd: number;             // 0 = whole song
  snap: number;                // 0 = 1 bar, 1 = 1/2 bar, 2 = 1 beat, 3 = 1/2 beat, 4 = 1/4 beat, 5 = 1/8 beat, 6 = 1/16 beat
  nextId: number;
}

/** setArrangement / setNodeInArrangement / getArrangement result. `ok` false means refused, `arrangement` is unchanged. */
export interface ArrangementResult {
  ok: boolean;
  arrangement: Arrangement;
  /** getArrangement only: the panel's Live switch, see setArrangementLive. */
  live?: boolean;
}

/**
 * 30Hz push, only when changed. currentSegment maps a lane key ("nodeId"
 * for a switch lane, "nodeId:paramId" for an automation lane) to the id of
 * the clip in effect, absent in a gap.
 */
export interface ArrangementLiveEvent {
  detachedNodeIds: number[];
  detachedAutomation: string[]; // "nodeId:paramId"
  currentSegment: Record<string, number>;
}

/**
 * Automation record (the removed spec 2026-11-07-automation-record-design (git history)): one open take in the arrangement-recording push. Mirrors
 * ProjectController::RecordingTakeView, by hand (AGENTS.md gotcha #8).
 * `points`/`changes` hold only what was added since the previous push.
 */
export interface RecordingTake {
  id: number;                       // unique per take: a lane that latches again is a new take
  lane: string;                     // "nodeId:paramId" (automation) or "nodeId" (switch), the panel's lane key
  kind: "automation" | "switch";
  start: number;                    // song beats
  provisional: boolean;             // no lane yet: one is created at commit
  points: [number, number][];       // automation: [beats, fraction of the knob's sweep]
  changes: [number, number][];      // switch: [beats, input port] (0 = nothing plays)
}

/** The arrangement-recording push, see TransportBridge::pushArrangementRecordingEvent. */
export interface ArrangementRecordingEvent {
  armed: boolean;
  commits: number;                  // bumped by each commit: refetch the arrangement
  takes: RecordingTake[];
  notices: string[];                // toast messages (lane limit, clip limit)
}

/** Mirrors arrangementLimits in ArrangementTypes.h. */
export const ARRANGEMENT_LIMITS = {
  maxLanes: 64,
  maxAutomationLanes: 32,
  maxPointsPerClip: 512,
  maxClipsPerLane: 256,
  maxMarkers: 128,
  maxFlatSegments: 1024,
  maxSongBars: 9999,
  maxTempoPoints: 256,
  maxMeterChanges: 128,
  minBpm: 20,
  maxBpm: 300,
  minNumerator: 1,
  maxNumerator: 32,
  denominators: [2, 4, 8, 16],
} as const;

// AppSettings' arrangement view: how the panel reopens after a relaunch.
export interface ArrangementView {
  height: number;
  zoom: number;
  fullscreen: boolean;
}

export const EMPTY_ARRANGEMENT: Arrangement = {
  lanes: [],
  markers: [],
  tempoPoints: [],
  beatsPerBar: 4,
  beatUnit: 4,
  meterChanges: [],
  tempoLaneShown: false,
  meterRowShown: false,
  songEnd: 0,
  loopEnabled: false,
  loopStart: 0,
  loopEnd: 0,
  snap: 0,
  nextId: 1,
};

// Pushed at ~30Hz from LiveStateBridge::pushMeterUpdateEvent (§6.1's
// "meter-update" event — named in the original spec, unimplemented until
// now, see docs/agents/architecture.md). One entry per currently-wired edge
// (audio: `level` is a smoothed 0..1 peak, `rms` a separately-smoothed 0..1
// average-loudness reading — see Source/Nodes/LevelTapProcessor.h for how
// the two ballistics differ; midi: both fields just mirror the same 0..1
// value that jumps on a note-on and decays), keyed by edge id so
// LevelEdge.tsx (peak only) and nodes/meterShared.tsx's meter widgets (both
// fields) can look up just their own wire's value. An edge with no live tap
// (e.g. a Control edge — delivered by ModulationRouter, not GraphModel::
// wireLiveConnection's level-tap path, see GraphTypes.h) simply reports 0
// for both, same as GraphModel::getEdgeLevel/getEdgeRmsLevel's own
// "unknown -> 0" contract.
//
// Added for the canvas Signal Field background (see signalField/), which
// wants richer per-edge detail than the plain wire glow ever needed:
// `rmsLeft`/`rmsRight` (audio edges only, per-channel — 0/0 for a Midi
// edge, which never touches these) let it render stereo-aware brightness
// instead of one merged figure; `note` (Midi edges only, the triggering
// note number 0-127 — see LevelTapProcessor::getLastNoteNumber) is OMITTED
// entirely rather than sent as some sentinel number when no note has fired
// yet, so its mere presence means "a real note"; `controlValue` (Control
// edges only) is this edge's own live modulation contribution to its
// target, as a unitless fraction (roughly [-1, 1]) — NOT its static
// amount/depth knob setting, and NOT the target's own real-world units —
// see GraphModel::getEdgeControlValue's own doc comment for why;
// `dominantTone` (audio edges only, but always sent as a meaningful 0 for
// every other edge) is a normalized log-scale spectral-tilt / brightness
// estimate, 0 near 60 Hz, 1 near 12 kHz — see LevelTapProcessor::
// getDominantTone. The existing hand-sync caveat with GraphTypes.h does
// not apply here (EdgeMeterLevel is a ProjectController struct), but this
// shape is still hand-synced against LiveStateBridge::pushMeterUpdateEvent.
export interface MeterUpdateEvent {
  // Parallel arrays, not one object per edge - see
  // LiveStateBridge::pushMeterUpdateEvent for why. Index i of every array below
  // describes the same edge, ids[i], and every array has the same length.
  ids: number[];
  level: number[];
  rms: number[];
  rmsL: number[];
  rmsR: number[];
  ctl: number[];
  tone: number[];
  // Added for the Meter node views design's Phase 1 (Level view). Same
  // "every edge, harmless default if not applicable" contract as every other
  // field here; tpL/tpR are 0 on any edge whose tap has truePeakEnabled
  // false, meaning every edge not feeding a Meter or Output node.
  peakL: number[];
  peakR: number[];
  tpL: number[];
  tpR: number[];
  clip: number[];
  // -1 where that edge has never seen a note on. The store drops those
  // rather than writing them into edgeMidiNotes.
  note: number[];
}

// Zoom-aware windowed waveform peaks — fetched via
// bridge.getSampleWaveformWindow(path, startSeconds, endSeconds, buckets),
// used by both SamplerNode.tsx's visualizer (whole file, buckets == 256, for
// pixel-identical parity with the old fixed-bucket call it replaced) and
// AudioLoopNode.tsx/AudioLoopEditor.tsx's per-track/per-clip waveforms (an
// arbitrary sub-window, zoom-dependent bucket count — see
// audioLoopShared.ts). NOT pushed (a fetched window changes only when the
// caller asks for a different one; there's nothing to poll for on a 30Hz
// timer). `minPeaks`/`maxPeaks` are parallel arrays, one entry per bucket
// spanning `[windowStartSeconds, windowEndSeconds]` of the file (see
// ProjectController::getSampleWaveformWindow), each in [-1, 1] — bucket index
// is therefore proportional to playback time within that window, which is
// what lets the frontend line up the Attack/Release shading (computed from
// those params' millisecond values and `durationSeconds`) against the same
// axis. `durationSeconds` is always the file's WHOLE-file duration,
// independent of the requested window; `windowStartSeconds`/
// `windowEndSeconds` echo back the actual (file-bounds-clamped) window the
// buckets were computed over, so a caller that requested `endSeconds <= 0`
// ("to the end of the file") can still map bucket index back to real time
// without re-deriving the clamp itself. `ok` is false for an empty path or a
// file that can no longer be decoded (e.g. moved/deleted since it was
// loaded).
export interface SampleWaveformWindow {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  durationSeconds: number;
  windowStartSeconds: number;
  windowEndSeconds: number;
}

// Recorder live waveform (RecorderNode.tsx's in-progress waveform panel) —
// fetched via bridge.getRecorderWaveform(nodeId, sinceCount), NOT pushed —
// the bulk peak data has to stay off RecorderStateUpdateEvent's 30Hz push
// below; only the cheap waveformBucketCount/waveformGeneration scalars ride
// that. `minPeaks`/`maxPeaks` are only the buckets published after
// `sinceCount` (store.ts's syncRecorderWaveform accumulates them onto what
// it already has); `count`/`generation` are the fresh, authoritative values
// as of this call, the caller's new baseline for its next fetch. `ok` is
// false for an unknown/wrong-kind node or one with no live processor.
export interface RecorderWaveformDelta {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  count: number;
  generation: number;
}

// RecorderWaveformDelta's exact analogue for a Resampler node's in-progress
// capture — see ProjectController::getResamplerWaveform.
export interface ResamplerWaveformDelta {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  count: number;
  generation: number;
}

// One take a Recorder node has recorded this session — see
// ProjectController::getRecorderTakeHistory. In-memory/session-only (does
// not survive an app restart/project reload) and deliberately carries no
// file path: export always resolves (nodeId, takeIndex) natively, never a
// raw path handed back from here — see bridge.exportRecorderTake.
export interface RecorderTake {
  fileName: string;
  durationSeconds: number;
  sizeBytes: number;
  recordedAtMs: number;
  bitDepth: number;
}

// RecorderTake's counterpart for a MidiRecorder node — see
// ProjectController::getMidiRecorderTakeHistory. Same in-memory/session-only
// contract as RecorderTake, but deliberately carries no notes array (only a
// summary) — a take's actual notes are only ever sent when it is turned
// into a new Piano Roll (bridge.createPianoRollFromMidiRecorderTake) or exported to a file
// (bridge.exportMidiRecorderTake), both resolved by (nodeId, takeIndex)
// natively, same "no raw data handed back speculatively" contract
// RecorderTake sets for its own file path.
export interface MidiRecorderTake {
  lengthBeats: number;
  noteCount: number;
  recordedAtMs: number;
}

// Pushed at ~30Hz from LiveStateBridge::pushSamplerPlaybackEvent — the Sampler
// waveform visualizer's live playhead. One entry per live Sampler node,
// unconditionally (same "cheap, don't bother diffing" contract
// MeterUpdateEvent/ModulationUpdateEvent/lfo-phase-update already use);
// `position` is the newest-triggered still-active voice's position,
// normalized to [0, 1) of the loaded sample, or -1 when nothing on that node
// is currently sounding — see SamplerProcessor::getCurrentPlaybackFraction's
// own doc comment. SamplerNode.tsx's playhead simply hides itself below 0
// rather than treating that as a real position.
export interface SamplerPlaybackEvent {
  positions: { nodeId: number; position: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMidiClockLedEvent: every live
// MIDI Clock's pulse LED (MidiClockNode.tsx). `lit` is true for a short
// flash after each pulse, see MidiClockProcessor.h's LED DESIGN NOTE.
export interface MidiClockLedEvent {
  values: { nodeId: number; lit: boolean }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMidiToControlEvent: every visible
// MIDI to Control node's five outputs (MidiToControlNode.tsx), in port order
// Pitch, Velocity, CC, Aftertouch, Bend. Bend is -1..1, the rest 0..1.
// Pushed at ~30Hz from LiveStateBridge::pushLooperEvent: every live Looper
// node's transport state (LooperNode.tsx). See LooperLiveState.
export interface LooperStateUpdateEvent {
  values: {
    nodeId: number;
    state: number;
    position: number;
    lengthSeconds: number;
    lengthBeats: number;
    canUndo: boolean;
    canRedo: boolean;
    synced: boolean;
    stopPending: boolean;
    targetBeats: number;
  }[];
}

export interface MidiToControlUpdateEvent {
  values: { nodeId: number; values: number[] }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMidiNoteActivityEvent - every
// visible MIDI Transpose / MIDI Velocity node's Note Ons since the last tick
// (Source/Nodes/MidiNoteActivity.h). `events` is flat, four per Note On,
// oldest first: in note, in velocity, out note, out velocity (0..127).
// `seq` counts every Note On the node ever recorded.
export interface MidiNoteActivityUpdateEvent {
  values: { nodeId: number; seq: number; events: number[] }[];
}

// Pushed at ~30Hz from FilesBridge::pushSamplePreviewEvent, for the Files
// tab's preview strip. `path` is the file the player holds, kept after it
// stops, and exactly the string previewSample() was given. `seconds` is the
// position in that file.
export interface SamplePreviewUpdateEvent {
  path: string;
  playing: boolean;
  seconds: number;
}

// Pushed at ~30Hz from LiveStateBridge::pushAudioLoopPlaybackEvent — the
// AudioLoop node's shared playhead (AudioLoopNode.tsx/AudioLoopEditor.tsx).
// One entry per live NodeKind::AudioLoop node, unconditionally, same "cheap,
// don't bother diffing" contract SamplerPlaybackEvent above uses; `position`
// is the current local beat position normalized to [0, 1) of
// audioLoopLengthBeats, or -1 when nothing is currently audible — see
// AudioLoopProcessor::getCurrentPlaybackFraction's own doc comment. Unlike
// PianoRollNode.tsx's playhead (derived client-side from ppqPosition, since
// PianoRoll is 100% transport-driven), this can't be derived the same way:
// Trigger/Hold/One-Shot are transport-independent by design, so this push
// event is the only source of truth in every mode alike.
export interface AudioLoopPlaybackEvent {
  positions: { nodeId: number; position: number }[];
}

// Pushed only on an actual change (not a fixed-rate poll like the events
// above — see WindowBridge::pushWindowMaximizeChangedEventIfChanged's own
// comment for why an event is checked for at the existing 30Hz cadence
// rather than driven off a dedicated listener). Keeps App.tsx's Toolbar
// minimise/restore icon correct even when the window's maximised state
// changes some way other than clicking that icon itself — Aero-snapping the
// custom drag region to the screen's top edge, for one, which
// handleStartWindowDrag's win32 caption-drag trick enables for free.
export interface WindowMaximizeChangedEvent {
  maximized: boolean;
}

// Pushed at ~30Hz from LiveStateBridge::pushModulationUpdateEvent — the
// modulation system's own visual-feedback event. One entry per param that
// currently has an active mappedControlPort (native or plugin node alike),
// carrying ModulationRouter's own last-delivered "base + every wired Control
// edge's contribution, clamped to range" value — NOT the param's cached base
// (that's still `value` on ParamDescriptor, only ever moved by dragging the
// knob). Distinct from param-changed on purpose: unlike that event, this one
// must never be treated as "the base changed" — see
// ProjectController::ModulatedValueChange's own comment on why conflating
// the two recreates a feedback loop syncPluginParams() had to be fixed to
// avoid.
export interface ModulationUpdateEvent {
  values: { nodeId: number; paramId: number; value: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushLfoPhaseUpdateEvent — the LFO
// waveform visualizer's own live-position feed (LfoNode.tsx). One entry per
// live NodeKind::Lfo node, carrying LfoProcessor::getCurrentPhase() directly
// (the DSP's own [0, 1) cycle position, not derived client-side from
// rate/sync), so a MIDI retrigger's phase reset shows up on the playhead
// with no special-case handling on this side.
export interface LfoPhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushEnvelopePhaseUpdateEvent — the
// ADSR envelope visualizer's own live-position feed (EnvelopeNode.tsx).
// Same shape/contract as LfoPhaseUpdateEvent just above, one entry per live
// NodeKind::Envelope node, carrying EnvelopeProcessor::getCurrentPhase()
// directly.
export interface EnvelopePhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushCurveLfoPhaseUpdateEvent — the
// curve LFO waveform visualizer's own live-position feed (CurveLfoNode.tsx).
// Same shape/contract as LfoPhaseUpdateEvent above, one entry per live
// NodeKind::CurveLfo node, carrying CurveLfoProcessor::getCurrentPhase()
// directly.
export interface CurveLfoPhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushNoiseScopeUpdateEvent: every
// live NodeKind::NoiseModulator node's scrolling scope window, computed by
// NoiseModulatorProcessor::computeScope so the UI never re-implements the
// noise hash. values[j] is the output at cycle position
// (first + j) / samplesPerCycle; position is the live cycle index plus
// phase.
export interface NoiseScopeUpdateEvent {
  values: {
    nodeId: number;
    position: number;
    first: number;
    // Grid density: 24, or 48 from 3 Octaves.
    samplesPerCycle: number;
    // The window ends at the live position (Sample In patched).
    pastOnly: boolean;
    values: number[];
    // Out B, on the same grid.
    valuesB: number[];
    // Gate Out notes as flat [start, end) position pairs.
    gates: number[];
    // The start of every loop pass in the window (Length on).
    loopStarts: number[];
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushSequencerAnchorEvent — the
// Sequencer step playhead's own live-position feed (SequencerNode.tsx). One
// entry per live NodeKind::Sequencer node, carrying
// SequencerProcessor::getLiveAnchorPpq() directly (the pattern-relative
// ppq offset every position calculation in processBlock() is measured
// from). Unlike PianoRollNode.tsx's playhead (derived client-side from raw
// ppqPosition alone), a Sequencer's on-screen step can't be derived that
// way once a Trigger or the One-Shot transport-start re-arm has moved this
// anchor away from 0 — same "transport-independent, so client-side ppq
// alone isn't enough" reasoning AudioLoopPlaybackEvent's own comment above
// already documents.
// Pushed at ~30Hz from LiveStateBridge::pushDrumKitUpdateEvent: per live
// Drum Kit node, per pad, a trigger counter (rises once per hit), the last
// hit's velocity 0..1 and the newest voice's playback fraction or -1.
export interface DrumKitUpdateEvent {
  values: { nodeId: number; triggers: number[]; velocities: number[]; positions: number[] }[];
}

// Also carries every Drum Pattern node's anchor (DrumPatternProcessor::
// getLiveAnchorPpq), keyed by node id like the Sequencer's.
export interface SequencerAnchorUpdateEvent {
  // `step`: the Sequencer's current step after Direction, -1 when idle or
  // for a Drum Pattern (SequencerProcessor::getLiveStep).
  values: { nodeId: number; anchorPpq: number; step?: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMidiSwitchUpdateEvent — every live
// NodeKind::MidiSwitch node's live-resolved active input and any manual
// switch still queued but not yet landed, read straight off
// MidiSwitchOutputProcessor's own atomics (not derived client-side from
// mode/grid/rotation), so a Rotation/Random switch shows up immediately
// with no special-case handling on this side — same "descriptor is
// authored/last-saved, this push is live" split lfoPhases/ppqPosition
// already establish. 0 means "nothing active yet"/"nothing queued"
// respectively (PortId 0 never occurs — see GraphTypes.h).
// `live`: Sequence mode is not following its sequence (a manual pick landed).
export interface MidiSwitchUpdateEvent {
  states: { nodeId: number; activeInput: number; pendingInput: number; live: boolean }[];
}

// AudioSwitch's exact analogue of MidiSwitchUpdateEvent above, pushed from
// LiveStateBridge::pushAudioSwitchUpdateEvent as "audio-switch-update".
export interface AudioSwitchUpdateEvent {
  states: { nodeId: number; activeInput: number; pendingInput: number; live: boolean }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushCompressorGainReductionEvent — the
// Compressor node's gain-reduction meter (CompressorNode.tsx). One entry per
// live NodeKind::Compressor node, carrying CompressorProcessor::
// getCurrentGainReductionDb() directly (always >= 0; 0 means unity).
// Pushed at ~30Hz from LiveStateBridge::pushSaturationStateEvent: every
// live Saturation node's peaks since the last tick (linear: input after
// Input Gain, output, and |x| reaching the shaper), its Auto Gain correction
// in dB and its reported latency (samples, and ms at the node's rate).
// SaturationNode.tsx.
export interface SaturationStateUpdateEvent {
  values: {
    nodeId: number;
    inputPeak: number;
    outputPeak: number;
    shaperPeak: number;
    autoGainDb: number;
    latencySamples: number;
    latencyMs: number;
  }[];
}

// LiveStateBridge::pushSaturationCurveEvent: each live Saturation node's
// static transfer curve, SaturationProcessor::transferPointCount (128)
// outputs for inputs -1..+1, computed by the backend so the frontend never
// re-implements a shaper. Arrives only when some curve changed
// (PushEventBatch drops identical payloads), plus the periodic resync.
export interface SaturationCurveUpdateEvent {
  values: { nodeId: number; curve: number[] }[];
}

export interface CompressorGainReductionUpdateEvent {
  values: { nodeId: number; gainReductionDb: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushFilterSpectrumEvent — the Filter
// node's low-res spectrum-analyzer overlay (FilterNode.tsx), measured at two
// points: `inputBands` is the raw signal reaching the node, `outputBands` is
// post-filter. One entry per live NodeKind::Filter node; each array is
// FilterProcessor::spectrumBandCount values, log-spaced ~20 Hz..min(20 kHz,
// Nyquist), already normalized to [0, 1] (0 = -100 dBFS noise floor, 1 =
// 0 dBFS) with the analyzer's fall-off ballistics applied backend-side. Same
// unconditional-every-tick/no-diffing contract as CompressorGainReductionUpdateEvent
// above.
export interface FilterSpectrumUpdateEvent {
  values: { nodeId: number; inputBands: number[]; outputBands: number[] }[];
}

// Pushed on the same half-rate ticks as FilterSpectrumUpdateEvent from
// LiveStateBridge::pushParametricEqSpectrumEvent — every live Parametric EQ
// node's post-EQ spectrum (ParametricEqNode.tsx). `bands` is
// ParametricEqProcessor::spectrumBandCount (64) values on the same log
// 20 Hz..20 kHz axis and [0, 1] scale as FilterSpectrumUpdateEvent's.
export interface EqSpectrumUpdateEvent {
  values: { nodeId: number; bands: number[] }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushVocoderBandEvent: every live
// Vocoder's modulator band envelopes, lowest band first, one value per
// active band (8..32), [0, 1] over -60..0 dBFS (VocoderNode.tsx's bars).
export interface VocoderBandUpdateEvent {
  values: { nodeId: number; bands: number[] }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushArpeggiatorStateEvent — every live
// Arpeggiator's held notes (`pitches`, at most 16, in the order the pattern
// walks them) and the step it last fired (ArpeggiatorNode.tsx's step strip).
// `step` indexes `pitches`: -1 idle, -2 every note (Chord mode). `octave` is
// the octave that step played, 0-based.
export interface ArpeggiatorStateUpdateEvent {
  values: { nodeId: number; pitches: number[]; step: number; octave: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushGranularStateEvent — every live
// Granular node's sounding grains (GranularNode.tsx's waveform dots).
// `grains` is flat [position, level, ...], both 0..1, position on the
// Position knob's own axis. `live` is true when the grains read the live
// ring; only then is `livePeaks` present: the ring's peak history, newest
// first (GranularProcessor::livePeakBuckets entries).
export interface GranularStateUpdateEvent {
  values: { nodeId: number; grains: number[]; live: boolean; livePeaks?: number[] }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushPitchTrackerStateEvent — every live
// Pitch Tracker's current reading plus the analysis hops since the last tick
// (PitchTrackerNode.tsx's readout and trail). `note` is the newest voiced
// hop's fractional MIDI note, -1 unvoiced; `sounding` the MIDI note held on,
// -1 none; `level` in dB. `pitches`/`notes` are per hop, oldest first, at
// `fps` hops per second. `seq` counts every hop ever written.
export interface PitchTrackerStateUpdateEvent {
  values: {
    nodeId: number;
    note: number;
    confidence: number;
    level: number;
    sounding: number;
    fps: number;
    seq: number;
    pitches: number[];
    notes: number[];
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushEnvelopeFollowerEvent - every
// live Envelope Follower's display hops since the last tick
// (EnvelopeFollowerNode.tsx's level history). Per hop, oldest first, at
// `fps` hops per second: `input` is the detector's input level in dB before
// Gain (-120 for silence), `output` is Mod Out, 0..1. Both are the hop's
// maximum. `seq` counts every hop ever written.
export interface EnvelopeFollowerUpdateEvent {
  values: {
    nodeId: number;
    fps: number;
    seq: number;
    input: number[];
    output: number[];
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushStereoUtilityEvent - every
// visible Stereo Utility's output StereoAnalyzer readings
// (StereoUtilityNode.tsx). `correlation` is -1..1, `width` side over mid
// energy (0 for mono). `gonioX`/`gonioY` are 96 points of the last block,
// rotated so mono is vertical, at 0.01.
export interface StereoUtilityUpdateEvent {
  values: {
    nodeId: number;
    correlation: number;
    width: number;
    gonioX: number[];
    gonioY: number[];
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMeterNodeUpdateEvent — every live
// NodeKind::Meter node's own MeterProcessor readings (ui/src/nodes/
// MeterNode.tsx's seven views). Output keeps reading
// MeterUpdateEvent's per-edge fields instead — see
// ProjectController::MeterNodeChange's own comment for why Meter's Level
// view moved off the edge tap in Phase 2 of the removed spec 2026-08-30-meter-node-views-design (git history). Same unconditional-every-tick/
// no-diffing contract as FilterSpectrumUpdateEvent above.
//
// `bands` (Phase 3, "Spectrum family") is present only while the node's own
// View param resolves to Spectrum or Spectrogram — both views share this
// one 96-value array (kMeterSpectrumBandCount), same normalised [0,1]
// convention FilterSpectrumUpdateEvent's inputBands/outputBands already use.
// Absent (not a stale/zeroed array) the rest of the time — see
// ProjectController::MeterNodeChange's own comment for why.
//
// `lufsM`/`lufsS`/`lufsI`/`lra`/`correlation`/`width` (Phase 4, "Remaining
// views") are always present, same "always processed regardless of
// activeView" contract as peakL/rmsL etc above — see MeterProcessor.h's own
// comment for why LoudnessMeter/StereoAnalyzer's correlation+width never
// gate on the tab strip. `scopeMin`/`scopeMax`/`gonioX`/`gonioY` follow the
// exact same "present only while its own view is active" optional contract
// `bands` already established — at most one of bands/scopeMin+scopeMax/
// gonioX+gonioY is ever present at once (Spectrum/Spectrogram XOR Scope XOR
// Gonio, never more than one view active — see the design spec's own "at
// most one array set ships per node" reasoning).
export interface MeterNodeUpdateEvent {
  values: {
    nodeId: number;
    peakL: number;
    peakR: number;
    rmsL: number;
    rmsR: number;
    truePeakL: number;
    truePeakR: number;
    // Linear, the highest true peak since the last loudness reset.
    truePeakMax: number;
    // Linear, the gauge level after the Ballistics param (L/R or Mid/Side).
    levelL: number;
    levelR: number;
    clipCount: number;
    lufsM: number;
    lufsS: number;
    lufsI: number;
    lra: number;
    correlation: number;
    width: number;
    bands?: number[];
    // Side's bands, in Mid/Side mode (`bands` is then Mid).
    bandsSide?: number[];
    scopeMin?: number[];
    scopeMax?: number[];
    gonioX?: number[];
    gonioY?: number[];
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushRecorderStateEvent — the Recorder
// node's live readout (RecorderNode.tsx), read straight off
// RecorderProcessor's own atomics. One entry per live NodeKind::Recorder
// node: `armed` mirrors the Arm param's own toggle state (also visible via
// the ordinary params array — kept here too since it's cheap and lets the
// readout stay self-contained); `recording` is true only while a take is
// actually being written (armed AND transport playing — see
// RecorderProcessor.h's own DESIGN NOTE), distinct from `armed` the same
// way a real recorder's "armed" and "recording" lights are; `elapsedSeconds`
// is the current take's own recorded duration, 0 whenever `recording` is
// false; `peakLevel`/`rmsLevel` are the same 0..1-linear-scale pair
// edgeLevels/edgeRmsLevels already use elsewhere (feed nodes/meterShared.tsx's
// ChannelDbMeter directly), measured post-Input-Gain (what's actually
// hitting the file), not the raw input. `waveformBucketCount`/
// `waveformGeneration` are cheap scalars only — store.ts's
// syncRecorderWaveform compares them against what it already has to decide
// whether to pull fresh buckets via bridge.getRecorderWaveform, and a
// generation change signals "a new take started, reset your accumulated
// waveform" (see RecorderProcessor.h's own "live waveform hand-off" DESIGN
// NOTE for why generation, not just a count decrease, is the reset signal).
export interface RecorderStateUpdateEvent {
  states: {
    nodeId: number;
    armed: boolean;
    recording: boolean;
    elapsedSeconds: number;
    peakLevel: number;
    rmsLevel: number;
    waveformBucketCount: number;
    waveformGeneration: number;
    // Armed with Ctrl+click and still waiting for the next bar line.
    waitingForBar: boolean;
  }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushHardwareInputStateEvent: the
// Hardware Input node's meter (HardwareInputNode.tsx). Peak/RMS are post-Gain,
// 0..1 linear like edgeLevels. `sourcePresent` is false when the chosen
// channels are not on the device (no input device, or too few channels).
export interface HardwareInputStateUpdateEvent {
  states: { nodeId: number; peakLevel: number; rmsLevel: number; sourcePresent: boolean }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMixerRecordStateEvent — the Mixer's
// per-channel record buttons (MixerNode.tsx). Bit N of each mask is input
// pair N+1: `recordingMask` = actually writing a take, `waitingForBarMask` =
// armed with Ctrl+click and waiting for the next bar line, `muteWaitingMask` =
// a Ctrl+clicked Mute waiting for the next bar line to switch.
export interface MixerRecordStateUpdateEvent {
  states: { nodeId: number; recordingMask: number; waitingForBarMask: number; muteWaitingMask: number }[];
}

// Pushed at ~30Hz from LiveStateBridge::pushMidiRecorderStateEvent —
// RecorderStateUpdateEvent's exact counterpart for a MidiRecorder node
// (MidiRecorderNode.tsx). No peak/RMS (this taps MIDI, not audio); in their
// place, `capturedEventCount` is this take's live raw event count so far and
// `overflowed` mirrors MidiRecorderProcessor::didOverflow() (the capture
// buffer filled up mid-take — some events from this take were dropped).
export interface MidiRecorderStateUpdateEvent {
  states: {
    nodeId: number;
    armed: boolean;
    recording: boolean;
    elapsedSeconds: number;
    capturedEventCount: number;
    overflowed: boolean;
  }[];
}

// Resampler node design (ResamplerNode.tsx) — RecorderStateUpdateEvent's
// counterpart, generalized with the section navigation/playback fields
// Recorder has no equivalent of. `capturing` mirrors `recording`;
// `elapsedBeats` is musical (this node's grid-boundary capture, not a plain
// elapsed-time clock); `playbackPosition` mirrors SamplerStateUpdateEvent's
// own "-1 means nothing sounding" contract. See
// ProjectController::ResamplerLiveState's own comment.
export interface ResamplerStateUpdateEvent {
  states: {
    nodeId: number;
    armed: boolean;
    capturing: boolean;
    elapsedBeats: number;
    // The RUNNING SEGMENT's own Length in beats, or 0 for "Free" — see
    // ResamplerCaptureProcessor::getCaptureLimitBeats. Lets the node draw a
    // real progress bar across its segment-length-wide waveform box instead
    // of an open-ended elapsed count.
    limitBeats: number;
    peakLevel: number;
    rmsLevel: number;
    overran: boolean;
    waveformBucketCount: number;
    waveformGeneration: number;
    // How many buckets one whole segment is worth, or 0 for Length = Free.
    // The live capture is drawn across count/waveformBucketsPerSegment of the
    // waveform box, which is what makes that box a fixed segment-length-wide
    // canvas rather than a strip that rescales as buckets arrive.
    waveformBucketsPerSegment: number;
    sectionCount: number;
    selectedSection: number;
    playbackPosition: number;
  }[];
}
