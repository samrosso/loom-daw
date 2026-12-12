// Hand-synced with GraphTypes.h and GraphStateSerialization.cpp.
// ProjectControllerTests checks NodeKind and pluginFormat.

export type NodeKind =
  | "gain"
  | "pan"
  | "mixer"
  | "input"
  | "output"
  // Two live halves, see NodeKind::FeedbackDelay. Not in the palette.
  | "feedbackDelay"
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
  // One synthesized drum, see Source/Nodes/DrumSynthProcessor.h.
  | "drumSynth"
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
  // Notes to chords and 8-slot progressions, see Source/Nodes/ChordProcessor.h.
  | "chord"
  | "arpeggiator"
  | "midiTranspose"
  // Reshapes Note On velocity, see Source/Nodes/MidiVelocityProcessor.h.
  | "midiVelocity"
  // Internal clock pulse generator, see Source/Nodes/MidiClockProcessor.h.
  | "midiClock"
  // One MIDI In, 2..8 MIDI Outs. Split rules and details:
  // see Source/Nodes/MidiSplitterProcessor.h.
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
  // Groups are never spawned from the palette.
  | "group"
  | "groupInput"
  | "groupOutput"
  | "unknown";

// The addable subset of NodeKind. Each spawns fully formed.
// Exception: "plugin" is empty until instantiatePlugin().
// "macro" and "buttonMacro" start with one item, max 16.
// "pianoInput" is independent of Settings > MIDI.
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
  "drumSynth",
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
  "chord",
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
  // Control outs only: the source's native range.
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
  // Double-click reset value. Set once at creation.
  // `value` is C++'s `defaultValue`, which mutates.
  resetValue: number;
  // Discrete choice. Not a modulation target unless quantized.
  stepped: boolean;
  // Stepped, yet cables drive it. Renders as a snapping knob.
  quantized?: boolean;
  // Log taper, set server-side from the name.
  // ModulationRouter applies depth over the log sweep.
  logarithmic: boolean;
  // Stepped choice names, index i is rangeStart + i.
  // Absent for numeric or on/off params.
  options?: string[];
  // Set when a Control input port exists. Else absent.
  mappedControlPort?: number;
  // Mirrored onto the parent Group. Unrelated to `exposed`.
  exposedToGroup: boolean;
  // Group mirror only: the real target. Both or neither.
  groupExposedFromNode?: number;
  groupExposedFromParam?: number;
}

// Extra input buses. Disabled ones have no port.
// FreezeInfo is what a freeze target rendered.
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

// Times are in beats.
export interface MidiNoteDescriptor {
  pitch: number;
  startBeat: number;
  lengthBeats: number;
  velocity: number;
  // Play probability 0..1, Sequencer only. Absent means 1.
  chance?: number;
  // Sequencer only. Hits per step 1..4, absent means 1.
  ratchet?: number;
  // Sequencer only. SequencerProcessor::Condition, absent means always.
  condition?: number;
  // Sequencer only. 1 ties legato into next. Absent: none.
  link?: number;
  // Stable id. 0 or absent: withNoteIds fills it.
  id?: number;
}

// Lane values are [0, 1], points sorted, in beats.
// kind 0 CC, 1 bend, 2 mod, portId 100 + id.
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

// How a clip fills lengthBeats at the project tempo.
// Natural, the default, plays at the native rate.
export const AUDIO_LOOP_STRETCH_MODES = [
  { value: 0, label: "Natural" },
  { value: 1, label: "Resample" },
  { value: 2, label: "WSOLA" },
  { value: 3, label: "Phase Vocoder" },
] as const;

// A clip. startBeat and lengthBeats are in beats.
// sourceOffsetSeconds is a trim within the file.
// lengthBeats is the cut, never the stretch ratio.
// stretchBpm drives stretch. 0 means unset.
// `reversed` keeps sourceOffsetSeconds relative to played audio.
// gainDb is [-60, +12], -60 being silence.
// pitchSemitones is [-24, +24], timing unchanged.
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

// Array position IS the track identity.
// Mute and solo resolve on the backend.
export interface AudioLoopTrackDescriptor {
  clips: AudioLoopClipDescriptor[];
  muted: boolean;
  soloed: boolean;
  // Display only. Empty or absent: "Track N", and trackColor(index).
  name?: string;
  colour?: string;   // "#rrggbb"
}

// x is [0, 1), y is [-1, 1].
// `curve` bends the segment to the next point.
// evaluateCurve in curveLfoShared.ts mirrors CurveLfoProcessor.
export interface CurveLfoPoint {
  x: number;
  y: number;
  curve: number;
}

// Step length in beats, sixteenth granularity.
export interface MidiSwitchRotationStep {
  inputPort: number;
  lengthBeats: number;
}

export interface MidiSwitchInputWeight {
  inputPort: number;
  weight: number;
}

// Button identity only. The "down" state is never stored.
export interface ButtonMacroButton {
  id: number;
  name: string;
}

// No samplePath on purpose: resolve by `(nodeId, index)`.
export interface ResamplerSection {
  name: string;
  // Start within the session file all segments share.
  startSeconds: number;
  lengthBeats: number;
  // Length being cut at. 0 means Free or old save.
  nominalLengthBeats: number;
  sourceBpm: number;
  durationSeconds: number;
  // Valid audio before startSeconds, for negative offsets.
  preRollSeconds: number;
}

// One Drum Kit pad. `customName` is empty when none.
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
  // 0 means project root. Always present.
  parentGroupId: number;
  // Box label. Absent falls back to a kind default.
  name?: string;
  // "#rrggbb" accent colour. Absent if unset.
  nodeColor?: string;
  // Editor view JSON, never parsed by the backend.
  editorView?: string;
  // Present only when in the Overview.
  // overviewX/Y are independent of x/y.
  inOverview?: boolean;
  overviewX?: number;
  overviewY?: number;
  // Plugin only. Empty until picked.
  pluginIdentifier?: string;
  pluginName?: string;
  pluginVendor?: string;
  pluginFormat?: "VST3" | "CLAP";
  // Out-of-process. `crashed` only matters when sandboxed.
  sandboxed?: boolean;
  crashed?: boolean;
  // Renders only on the audio thread.
  audioThreadOnly?: boolean;
  // On every frozen member: the target's id. Locked.
  frozenBy?: number;
  // Target only. `missing` means silence until unfrozen.
  freeze?: FreezeInfo;
  // Plugins only. All params, not just the sent ones.
  // Get the rest from getPluginParamList.
  paramCount?: number;
  // Only for plugins with extra input buses.
  pluginInputBuses?: PluginBusDescriptor[];
  // pianoroll, sequencer, midiRecorder.
  // Sequencer pitch is 60 plus offset, length is Decay.
  // midiRecorder holds the last take.
  notes?: MidiNoteDescriptor[];
  patternLengthBeats?: number;
  // curveLfo or saturation: drawn curve.
  // Saturation x 0..1 maps shaper -1..+1, no wrap.
  curvePoints?: CurveLfoPoint[];
  // Oscillator "Custom" single-cycle shape.
  oscillatorWaveform?: CurveLfoPoint[];
  // sampler or granular. Empty until loaded.
  samplePath?: string;
  sampleFileName?: string;
  // drumKit: 16 pads, index i is note 36 + i.
  drumPads?: DrumPadInfo[];
  // pianoInput. Only the id is authoritative.
  // The name is a label for unplugged devices.
  midiInputDeviceId?: string;
  midiInputDeviceName?: string;
  // midiOutput, same contract.
  midiOutputDeviceId?: string;
  midiOutputDeviceName?: string;
  // midiSwitch and audioSwitch share these keys.
  // activeInput and queuedInput are last persisted values.
  // Live values come from the switch update events.
  activeInput?: number;
  queuedInput?: number;
  rotation?: MidiSwitchRotationStep[];
  weights?: MidiSwitchInputWeight[];
  // audioLoop. Array order is track identity.
  audioLoopTracks?: AudioLoopTrackDescriptor[];
  audioLoopLengthBeats?: number;
  // buttonMacro. `id` is stable, never renumbered.
  buttonMacroButtons?: ButtonMacroButton[];
  // resampler, in recording order. -1 means none selected.
  // Count comes from the "Section" param's range.
  resamplerSections?: ResamplerSection[];
  resamplerSelectedSection?: number;
  // Tunnels: channel name. Empty means unlinked.
  tunnelChannel?: string;
  // note. noteColor is a KEY, mapped by NoteNode.tsx.
  // Width and height are independent of x/y.
  noteText?: string;
  noteFontSize?: number;
  noteColor?: string;
  noteWidth?: number;
  noteHeight?: number;
  // meter box size.
  meterWidth?: number;
  meterHeight?: number;
  // pianoroll size and scroll. Scroll is never undoable.
  pianoRollWidth?: number;
  pianoRollHeight?: number;
  pianoRollScrollX?: number;
  pianoRollScrollY?: number;
  // CC, pitch-bend and mod lanes, GraphTypes.h PianoRollLane.
  pianoRollLanes?: PianoRollLane[];
  // Required by React Flow's Node<NodeData> constraint.
  [key: string]: unknown;
}

export interface EdgeDescriptor {
  id: number;
  fromNode: number;
  fromPort: number;
  toNode: number;
  toPort: number;
  // Control edges only: bipolar depth, 0 inert.
  amount: number;
  // true remaps the source to [0,1] first.
  unipolar: boolean;
  // Required by React Flow's Edge constraint.
  [key: string]: unknown;
}

export interface GraphState {
  nodes: NodeDescriptor[];
  edges: EdgeDescriptor[];
  canUndo: boolean;
  canRedo: boolean;
  tempo: number;   // Project-wide BPM, see TransportState.h.
  // Not persisted. See TransportState.h.
  isPlaying: boolean;
}

// For edits needing no graph refetch, see syncState().
export type SyncState = Pick<GraphState, "canUndo" | "canRedo" | "tempo" | "isPlaying">;

// SyncState plus a fresh edge, or null.
export type EdgeSyncState = SyncState & { edge: EdgeDescriptor };

// Backend-diffed topology change, so no cascade logic here.
// New items whole, removed ids, reparented pairs.
// `updatedNodes` were edited in place. null on bad args.
export type GraphDelta = SyncState & {
  addedNodes: NodeDescriptor[];
  updatedNodes: NodeDescriptor[];
  addedEdges: EdgeDescriptor[];
  removedNodeIds: number[];
  removedEdgeIds: number[];
  reparented: { id: number; parentGroupId: number }[];
};

// One node edited in place, plus `extraNodes`.
// `edges` is every current edge touching them.
// False when refused.
export type NodePatch = SyncState & {
  node: NodeDescriptor;
  extraNodes: NodeDescriptor[];
  edges: EdgeDescriptor[];
  removedEdgeIds: number[];
};

// addGroupPort: I/O node, parent Group and new port id.
export type AddGroupPortResult = NodePatch & { portId: number };

// `changed`: a take landed. `patch` may be null.
export interface StopResult {
  changed: boolean;
  patch: NodePatch | null;
}

// newNodeIds is in request order, failures omitted.
export type DuplicateNodesResult = GraphDelta & { newNodeIds: number[] };

// Delta plus the new id. Bare 0 on failure.
export type AddNodeResult = GraphDelta & { newNodeId: number };

// Delta plus groupId. null on failure.
export type CreateGroupResult = GraphDelta & { groupId: number };

// Pushed by PluginBridge.
export interface PluginGuiStateEvent {
  nodeId: number;
  visible: boolean;
}

export interface ParamChangedEvent {
  nodeId: number;
  paramId: number;
  value: number;
}

// Pushed on crash state change.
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

// One scanned plugin. `id` is its file path.
// Favorites arrive already sorted first.
export interface AvailablePluginDescriptor {
  id: string;
  name: string;
  vendor: string;
  format: "VST3" | "CLAP";
  favorite: boolean;
}

// Pushed during and after a scan.
export interface PluginScanProgressEvent {
  scanning: boolean;
  found: number;
  failed: number;
}

// A file whose isolated scan failed. See FailedPluginInfo.
export interface FailedPluginScan {
  path: string;
  format: "VST3" | "CLAP";
  reason: string;
  willRetry: boolean;
}

// Settings > General.
// defaultTempo only affects new projects.
// Autosave waits until a project has a file.
export interface GeneralSettings {
  defaultTempo: number;
  autosaveEnabled: boolean;
  autosaveIntervalMinutes: number;
  // Polarity a new modulation cable starts at. Existing cables are untouched.
  defaultModulationUnipolar: boolean;
  debugLoggingEnabled: boolean;
  // Shows the debug overlay. Writes nothing to disk.
  debugInfoEnabled: boolean;
  // Hidden fallback to JUCE's renderer.
  legacyGraphRendererEnabled: boolean;
  // Use the High Performance power plan while Loom runs.
  highPerformancePowerPlanEnabled: boolean;
  // Per-user .loomproj file association.
  fileAssociationEnabled: boolean;
}

// The local Control API server, ControlApiBridge.
// forced: LOOM_CONTROL_API=1 keeps it on whatever Settings says.
export interface ControlApiState {
  enabled: boolean;
  forced: boolean;
  port: number;
  clients: number;
  discoveryFile: string;
}

// An API client changed the project. The UI resyncs.
export interface ExternalChangeEvent {
  commands: string[];
}

// Settings > Visual, persisted in AppSettings.
// pageZoom: 1 = 100%, clamped server-side.
// accentHue: OKLCH, wrapped to [0, 360).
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
// Chromium's zoom ladder.
export const PAGE_ZOOM_STEPS = [0.5, 0.67, 0.75, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2];

// Pushed after a double-clicked load attempt.
export interface ProjectOpenedEvent {
  ok: boolean;
  fileName: string;
}

// Dirty project: answer with resolvePendingProjectOpen().
export interface ProjectOpenRequestEvent {
  fileName: string;
}

// Debug overlay stats. Latencies are in samples.
// audioCpuLoad 1.0 means the whole budget used.
export interface DebugStats {
  audioDeviceOpen: boolean;
  audioDeviceName: string;
  sampleRate: number;
  bufferSize: number;
  outputLatencySamples: number;
  inputLatencySamples: number;
  audioCpuLoad: number;
  xruns: number;
  // Worst recent callback as buffer fraction, plus overruns.
  worstCallbackLoad: number;
  callbackOverruns: number;
  modulationBlockSize: number;
  nodeCount: number;
  edgeCount: number;
  pluginNodeCount: number;
  graphLatencySamples: number;
  // Renderer stats since the last poll.
  // efficiency is -1 when no parallel pass ran.
  // renderEngine "juce" is the legacy fallback.
  renderThreads: number;
  renderEngine: "loom" | "juce";
  renderThreadBusy: number[];
  renderParallelEfficiency: number;
  renderSerialPasses: number;
  renderParallelPasses: number;
  renderPassWorkUs: number;
  renderParallelism: number;
  // 30Hz tick cost, gap and slowest section.
  uiTickMs: number;
  uiTickGapMs: number;
  uiTickSlowestMs: number;
  uiTickSlowestSection: string;
}

// Settings > Audio catalogue.
// Device lists cover only the active driver type.
export interface AudioDeviceOptions {
  deviceTypes: string[];
  currentType: string;
  outputDeviceNames: string[];
  inputDeviceNames: string[];
  sampleRates: number[];
  bufferSizes: number[];
  // 0 shows as `Off (buffer size)`.
  modulationBlockSizes: number[];
  // Audio threads select: what Auto resolves to here.
  // Also the highest fixed count, the logical cores.
  autoAudioThreads: number;
  maxAudioThreads: number;
}

// The actually open setup. isOpen false: no device.
export interface AudioDeviceSettings {
  deviceType: string;
  outputDeviceName: string;
  inputDeviceName: string;
  sampleRate: number;
  bufferSize: number;
  // Sub-block size, 0 off. Applied live.
  modulationBlockSize: number;
  // 0 Auto, 1 Off, 2..max fixed. Includes audio thread.
  audioThreads: number;
  isOpen: boolean;
  // Input channel names, as nodes number them.
  inputChannelNames: string[];
  // Total graph latency in samples. Informational.
  graphLatencySamples: number;
}

// MIDI device catalogue plus the open identifier, "" none.
export interface MidiDeviceOptions {
  devices: { identifier: string; name: string }[];
  openIdentifier: string;
  // Kept across unplugs. Non-empty with no openIdentifier
  // means "disconnected, will auto-reopen".
  desiredIdentifier: string;
  // For MIDI Output nodes. Settings ignores it.
  outputDevices: { identifier: string; name: string }[];
}

// Mirrors MidiMapping in MidiMappingManager.h.
// `invert` is unscoped; `relativeAccumulated` is server-only.
export type MidiMappingMessageType = "controllerChange" | "noteOn" | "noteOff" | "pitchBend";

// Only meaningful for stepped targets.
export type MidiTakeoverMode = "jump" | "pickup" | "scale";

// "param" uses targetParamId. The others use targetPortId.
// "buttonMacro" and "drumPad" are forced momentary.
// For "drumPad", targetPortId is the pad index.
// The server decides this.
export type MidiMappingTargetKind = "param" | "switchInput" | "buttonMacro" | "drumPad";

export interface MidiMapping {
  id: number;
  deviceIdentifier: string;
  channel: number;
  messageType: MidiMappingMessageType;
  number: number;
  targetNodeId: number;
  targetParamId: number;
  // Which target field applies.
  targetKind: MidiMappingTargetKind;
  // Port targets only. 0 when "param".
  targetPortId: number;
  // Depth knob state, continuous targets only.
  amount: number;
  unipolar: boolean;
  // Ignored when `relative`.
  takeoverMode: MidiTakeoverMode;
  // CC only, flagged manually: capture can't detect it.
  relative: boolean;
  // Note only: active while held. Makes takeoverMode moot.
  momentary: boolean;
}

// ~30Hz. Target fields only while active.
export interface MidiLearnStateEvent {
  active: boolean;
  targetNodeId?: number;
  targetParamId?: number;
  // Only while active.
  targetKind?: MidiMappingTargetKind;
  targetPortId?: number;
  // Re-learn only.
  relearnMappingId?: number;
  // The blocking mapping, after a blocked capture.
  // Cleared when the next learn starts.
  conflictMappingId?: number;
}

// ~30Hz activity LED. `active` is held briefly.
export interface MidiControllerUpdateEvent {
  active: boolean;
}

// What a file can become on the canvas.
export type FileBrowserKind = "folder" | "audio" | "midi" | "project" | "preset";

// One listing entry, fetched on demand.
export interface FileBrowserEntry {
  name: string;
  path: string;
  isDirectory: boolean;
  kind: FileBrowserKind;
  // Always false on the virtual "Favorites" entry.
  isFavorite: boolean;
  // Only on the synthetic Favorites entry. Else absent.
  isFavoritesFolder?: boolean;
  // Only on the pinned "Records" entry, a real folder.
  isRecordsFolder?: boolean;
  // Preset files only: a group preset.
  presetIsGroup?: boolean;
}

// `cancelled` entries are partial. Ignore them.
export interface FileSearchResult {
  entries: FileBrowserEntry[];
  truncated: boolean;
  cancelled: boolean;
}

// Help > About info.
export interface AppInfo {
  version: string;
  copyright: string;
  sourceUrl: string;
  hasNotices: boolean;
}

// WindowBridge::handleOpenAppLink's fixed targets.
export type AppLinkTarget = "source" | "releases" | "license" | "notices";

// A node inside a .loomproj. `id` is file-local.
export interface ProjectContentItem {
  id: number;
  parentGroupId: number;
  kind: NodeKind;
  name: string;
  pluginName: string;
}

// One preset. `path` stays valid across renames.
export interface PresetEntry {
  name: string;
  path: string;
}

// ~30Hz "playhead". ppqPosition counts from last Stop.
// timeInSeconds comes from the sample clock.
// So it stays exact across tempo changes.
export interface TransportPositionEvent {
  ppqPosition: number;
  timeInSeconds: number;
}

/** Transport stopped itself at song end. See BridgeContext::pushTransportState. */
export interface TransportStateEvent {
  isPlaying: boolean;
}

// --- Arrangement panel ---------------------------------------------------
// Hand-synced with Source/Arrangement. Beats everywhere.

export type ArrangementSegmentKind = "input" | "off" | "auto";

/** A free clip on a lane: what its switch does over [start, start + length). Gaps between clips are Off. */
export interface ArrangementClip {
  id: number;                  // Unique across clips and markers, never reused.
  name: string;                // Empty: the panel shows the value alone.
  colour: string;              // "#rrggbb", from node palette or custom.
  start: number;               // Beats.
  length: number;              // Beats.
  kind: ArrangementSegmentKind; // Switch lanes only.
  port: number;                // Input port id, for "input" only.
  points: ArrangementAutomationPoint[]; // Automation only. Sorted, at least one.
}

/** One point of an automation clip's curve. Mirrors ArrangementAutomationPoint. */
export interface ArrangementAutomationPoint {
  offset: number;              // Beats from clip start, [0, length].
  value: number;               // [0, 1] fraction of knob sweep.
  tension: number;             // [-1, 1], bends the following segment.
}

/**
 * "switch": clips drive one switch, gaps are Off.
 * "automation": curves on one knob, gaps keep its value.
 * "audioLoop" and "pianoRoll": no clips of their own.
 * The panel edits the node, which plays in arrangement mode.
 */
export type ArrangementLaneKind = "switch" | "automation" | "audioLoop" | "pianoRoll";

export interface ArrangementLane {
  kind: ArrangementLaneKind;
  nodeId: number;
  paramId: number;             // Automation lanes only.
  clips: ArrangementClip[];    // Sorted, no overlap. Empty for audioLoop and pianoRoll.
  // Display only. 0 height means default.
  // Collapsing keeps height.
  height: number;
  collapsed: boolean;
  colour: string;              // "#rrggbb", random on add. New clips inherit.
}

/** A named song landmark. Purely visual: no effect on playback. */
export interface ArrangementMarker {
  id: number;
  name: string;
  colour: string;              // "#rrggbb"
  start: number;               // beats
}

/**
 * Tempo lane point, after beat 0, the project tempo.
 * `ramp` false jumps here, true glides from the previous.
 */
export interface ArrangementTempoPoint {
  id: number;
  start: number;               // beats, > 0
  bpm: number;
  ramp: boolean;
}

/** Time signature numerator/denominator from 0-based bar `bar`, above 0. */
export interface ArrangementMeterChange {
  id: number;
  bar: number;
  numerator: number;
  denominator: number;       // 2, 4, 8 or 16
}

export interface Arrangement {
  lanes: ArrangementLane[];    // lane order
  markers: ArrangementMarker[];
  tempoPoints: ArrangementTempoPoint[];   // Sorted. Needs a song and Live off.
  beatsPerBar: number;                    // Bar 1's numerator.
  beatUnit: number;                       // Bar 1: 2, 4, 8, 16. Beats stay quarters.
  meterChanges: ArrangementMeterChange[]; // Sorted by bar.
  // Rows hidden until added, but shown while holding data.
  tempoLaneShown: boolean;
  meterRowShown: boolean;
  songEnd: number;            // Beats. 0: no song, auto-stop or following.
  loopEnabled: boolean;
  loopStart: number;
  loopEnd: number;             // 0 = whole song.
  snap: number;                // 0..6: 1 bar, 1/2 bar, 1..1/16 beat.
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
 * 30Hz, only on change. Maps lane key to the clip in effect.
 */
export interface ArrangementLiveEvent {
  detachedNodeIds: number[];
  detachedAutomation: string[]; // "nodeId:paramId"
  currentSegment: Record<string, number>;
}

/**
 * One open automation record take. Hand-synced with C++.
 * `points` and `changes` are only new since last push.
 */
export interface RecordingTake {
  id: number;                       // Unique per take. Re-latching makes another.
  lane: string;                     // Lane key: "nodeId:paramId" or switch "nodeId".
  kind: "automation" | "switch";
  start: number;                    // Song beats.
  provisional: boolean;             // No lane yet: commit creates one.
  points: [number, number][];       // Automation: [beats, knob sweep fraction].
  changes: [number, number][];      // Switch: [beats, input port]. Port 0: silent.
}

/** The arrangement-recording push, see TransportBridge::pushArrangementRecordingEvent. */
export interface ArrangementRecordingEvent {
  armed: boolean;
  commits: number;                  // bumped by each commit: refetch the arrangement
  takes: RecordingTake[];
  notices: string[];                // Lane and clip limit toasts.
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

// ~30Hz "meter-update". Lists only edges whose row changed.
// A `full` tick lists every live edge. The store replaces.
// A group is absent when it has no rows.
// Groups are parallel arrays. Index i is edge ids[i].
// dominantTone: 0 near 60 Hz, 1 near 12 kHz.
// Hand-synced with pushMeterUpdateEvent.
export interface MeterUpdateEvent {
  full: boolean;
  // Audio edges.
  a?: { ids: number[]; level: number[]; rms: number[]; rmsL: number[]; rmsR: number[]; tone: number[] };
  // MIDI edges. note -1 means none yet, the store drops it.
  m?: { ids: number[]; level: number[]; note: number[] };
  // Control edges: live modulation contribution, not the depth.
  c?: { ids: number[]; v: number[] };
  // Audio edges into an Output node only.
  p?: { ids: number[]; peakL: number[]; peakR: number[]; tpL: number[]; tpR: number[]; clip: number[] };
}

// Pulled on demand. Peaks are in [-1, 1] per bucket.
// durationSeconds is always the whole file.
// The window fields echo the clamped window.
// `ok` false: empty path or undecodable.
export interface SampleWaveformWindow {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  durationSeconds: number;
  windowStartSeconds: number;
  windowEndSeconds: number;
}

// Pulled, off the 30Hz push.
// Peaks cover only buckets after `sinceCount`.
// count and generation are the new baseline.
export interface RecorderWaveformDelta {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  count: number;
  generation: number;
}

// Resampler counterpart.
export interface ResamplerWaveformDelta {
  ok: boolean;
  minPeaks: number[];
  maxPeaks: number[];
  count: number;
  generation: number;
}

// A session-only take, with no file path on purpose.
export interface RecorderTake {
  fileName: string;
  durationSeconds: number;
  sizeBytes: number;
  recordedAtMs: number;
  bitDepth: number;
}

// MidiRecorder take summary, without notes.
export interface MidiRecorderTake {
  lengthBeats: number;
  noteCount: number;
  recordedAtMs: number;
}

// ~30Hz. `position` is [0, 1), -1 when silent.
export interface SamplerPlaybackEvent {
  positions: { nodeId: number; position: number }[];
}

// `lit` flashes briefly per pulse.
export interface MidiClockLedEvent {
  values: { nodeId: number; lit: boolean }[];
}

// MidiToControl outputs: Bend is -1..1, the rest 0..1.
// Looper transport state, see LooperLiveState.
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

// `events` is flat, four per Note On:
// in note, in velocity, out note, out velocity.
export interface MidiNoteActivityUpdateEvent {
  values: { nodeId: number; seq: number; events: number[] }[];
}

// `path` stays after stop, exactly as given.
export interface SamplePreviewUpdateEvent {
  path: string;
  playing: boolean;
  seconds: number;
}

// ~30Hz. `position` is [0, 1) of the loop, -1 silent.
// Trigger modes ignore transport, so only this knows it.
export interface AudioLoopPlaybackEvent {
  positions: { nodeId: number; position: number }[];
}

// Pushed only on change, covering Aero Snap too.
export interface WindowMaximizeChangedEvent {
  maximized: boolean;
}

// Live modulated values, not the base `value`.
// Never treat as a base change, or feedback loops.
export interface ModulationUpdateEvent {
  values: { nodeId: number; paramId: number; value: number }[];
}

// The DSP's own phase, so retriggers show.
export interface LfoPhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Same contract as LfoPhaseUpdateEvent.
export interface EnvelopePhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Same contract as LfoPhaseUpdateEvent.
export interface CurveLfoPhaseUpdateEvent {
  values: { nodeId: number; phase: number }[];
}

// Computed natively, so the UI never re-hashes noise.
// values[j] is at `(first + j)` / samplesPerCycle.
export interface NoiseScopeUpdateEvent {
  values: {
    nodeId: number;
    position: number;
    first: number;
    // Grid density: 24, or 48 from 3 Octaves.
    samplesPerCycle: number;
    // Window ends at live position, Sample In patched.
    pastOnly: boolean;
    values: number[];
    // Out B, on the same grid.
    valuesB: number[];
    // Gate Out notes as flat [start, end) position pairs.
    gates: number[];
    // Each loop pass start, with Length on.
    loopStarts: number[];
  }[];
}

// Sequencer anchor: ppq alone can't give the step.
// Triggers move it.
// DrumKitUpdateEvent: per pad hit counter, velocity, playback.
export interface DrumKitUpdateEvent {
  values: { nodeId: number; triggers: number[]; velocities: number[]; positions: number[] }[];
}

// Also carries Drum Pattern anchors.
export interface SequencerAnchorUpdateEvent {
  // `step` is -1 when idle or Drum Pattern.
  values: { nodeId: number; anchorPpq: number; step?: number }[];
}

// Live atomics, not derived. 0 means none.
// `live`: Sequence mode was overridden by a manual pick.
export interface MidiSwitchUpdateEvent {
  states: { nodeId: number; activeInput: number; pendingInput: number; live: boolean }[];
}

// AudioSwitch counterpart.
export interface AudioSwitchUpdateEvent {
  states: { nodeId: number; activeInput: number; pendingInput: number; live: boolean }[];
}

// Gain reduction is >= 0 dB.
// Saturation peaks are linear, since the last tick.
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

// 128 outputs for inputs -1..+1, computed natively.
// Arrives only on change or resync.
export interface SaturationCurveUpdateEvent {
  values: { nodeId: number; curve: number[] }[];
}

export interface CompressorGainReductionUpdateEvent {
  values: { nodeId: number; gainReductionDb: number }[];
}

// Pre and post spectra, log-spaced from 20 Hz.
// Normalised: 0 is -100 dBFS, 1 is 0 dBFS.
export interface FilterSpectrumUpdateEvent {
  values: { nodeId: number; inputBands: number[]; outputBands: number[] }[];
}

// 64 post-EQ bands, same scale. Half rate.
export interface EqSpectrumUpdateEvent {
  values: { nodeId: number; bands: number[] }[];
}

// Band envelopes, [0, 1] over -60..0 dBFS.
export interface VocoderBandUpdateEvent {
  values: { nodeId: number; bands: number[] }[];
}

// `step` indexes `pitches`: -1 idle, -2 Chord.
// `octave` is 0-based.
export interface ArpeggiatorStateUpdateEvent {
  values: { nodeId: number; pitches: number[]; step: number; octave: number }[];
}

// `notes` is flat [pitch, velocity, delayMs, ...], ascending.
// Slots and pitches are -1 when unset.
export interface ChordStateUpdateEvent {
  values: ({ nodeId: number } & ChordLiveState)[];
}

export interface ChordLiveState {
  input: number;
  root: number;
  slot: number;
  rest: boolean;
  held: boolean;
  keyRoot: number;
  // -2 off, -1 the main shape, else a slot.
  learn: number;
  clockSlot: number;
  clockFraction: number;
  notes: number[];
}

// `grains` is flat [position, level, ...], both 0..1.
// `livePeaks` only when live, newest first.
export interface GranularStateUpdateEvent {
  values: { nodeId: number; grains: number[]; live: boolean; livePeaks?: number[] }[];
}

// `note` -1 unvoiced, `sounding` -1 none, level in dB.
// Per hop, oldest first. `seq` counts all hops.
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

// Per hop maxima, oldest first.
// `input` in dB, -120 silent. `output` 0..1.
export interface EnvelopeFollowerUpdateEvent {
  values: {
    nodeId: number;
    fps: number;
    seq: number;
    input: number[];
    output: number[];
  }[];
}

// `width` is side over mid energy.
// 96 gonio points, rotated so mono is vertical.
export interface StereoUtilityUpdateEvent {
  values: {
    nodeId: number;
    correlation: number;
    width: number;
    gonioX: number[];
    gonioY: number[];
  }[];
}

// Meter node readings.
// Only the active view's arrays are present.
// Loudness and correlation values are always present.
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
    // Linear gauge level after Ballistics: L/R or Mid/Side.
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
    // Side's bands in Mid/Side mode. `bands` is Mid.
    bandsSide?: number[];
    scopeMin?: number[];
    scopeMax?: number[];
    gonioX?: number[];
    gonioY?: number[];
  }[];
}

// `recording` needs armed plus playing, unlike `armed`.
// Levels are post-Input-Gain, linear 0..1.
// A generation change means reset the waveform.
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
    // Ctrl+click armed, still waiting for the next bar.
    waitingForBar: boolean;
  }[];
}

// Post-Gain levels. `sourcePresent` false: channels missing.
export interface HardwareInputStateUpdateEvent {
  states: { nodeId: number; peakLevel: number; rmsLevel: number; sourcePresent: boolean }[];
}

// Bit N is input pair N+1.
export interface MixerRecordStateUpdateEvent {
  states: { nodeId: number; recordingMask: number; waitingForBarMask: number; muteWaitingMask: number }[];
}

// `overflowed`: buffer filled and events were dropped.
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

// `elapsedBeats` is musical. playbackPosition -1 is silent.
export interface ResamplerStateUpdateEvent {
  states: {
    nodeId: number;
    armed: boolean;
    capturing: boolean;
    elapsedBeats: number;
    // Segment Length in beats, 0 for "Free".
    limitBeats: number;
    peakLevel: number;
    rmsLevel: number;
    overran: boolean;
    waveformBucketCount: number;
    waveformGeneration: number;
    // Buckets per segment, 0 for Free. Fixes canvas width.
    waveformBucketsPerSegment: number;
    sectionCount: number;
    selectedSection: number;
    playbackPosition: number;
  }[];
}
