/**
 * Typed bridge to the C++ backend.
 *
 * JUCE's getNativeFunction handles the promise plumbing.
 * Don't hand-roll it, see docs/juce-webview-bridge.md.
 *
 * Each function needs a registration in Source/App/Bridge.
 * Those and types.ts are the other half.
 */
import { getNativeFunction } from "juce-framework-frontend";
import type {
  AddNodeResult,
  AudioDeviceOptions,
  AudioDeviceSettings,
  AudioLoopPlaybackEvent,
  AudioLoopTrackDescriptor,
  AudioSwitchUpdateEvent,
  AvailablePluginDescriptor,
  FailedPluginScan,
  CompressorGainReductionUpdateEvent,
  SaturationCurveUpdateEvent,
  SaturationStateUpdateEvent,
  CreateGroupResult,
  CurveLfoPhaseUpdateEvent,
  NoiseScopeUpdateEvent,
  CurveLfoPoint,
  DuplicateNodesResult,
  EdgeSyncState,
  EnvelopePhaseUpdateEvent,
  FilterSpectrumUpdateEvent,
  EqSpectrumUpdateEvent,
  VocoderBandUpdateEvent,
  ArpeggiatorStateUpdateEvent,
  ChordStateUpdateEvent,
  MidiClockLedEvent,
  MidiToControlUpdateEvent,
  MidiNoteActivityUpdateEvent,
  LooperStateUpdateEvent,
  GranularStateUpdateEvent,
  PitchTrackerStateUpdateEvent,
  EnvelopeFollowerUpdateEvent,
  StereoUtilityUpdateEvent,
  GeneralSettings,
  VisualSettings,
  DebugStats,
  GraphDelta,
  NodePatch,
  AddGroupPortResult,
  StopResult,
  GraphState,
  LfoPhaseUpdateEvent,
  MeterNodeUpdateEvent,
  MeterUpdateEvent,
  MidiControllerUpdateEvent,
  MidiDeviceOptions,
  ProjectOpenedEvent,
  ProjectOpenRequestEvent,
  MidiLearnStateEvent,
  MidiMapping,
  MidiNoteDescriptor,
  PianoRollLane,
  MidiRecorderStateUpdateEvent,
  MidiRecorderTake,
  MidiSwitchInputWeight,
  MidiSwitchRotationStep,
  MidiSwitchUpdateEvent,
  MidiTakeoverMode,
  ModulationUpdateEvent,
  ParamChangedEvent,
  PaletteNodeKind,
  PluginCrashedEvent,
  PortKind,
  PluginGuiStateEvent,
  PluginLoadResult,
  PluginScanProgressEvent,
  PresetEntry,
  RecorderStateUpdateEvent,
  HardwareInputStateUpdateEvent,
  MixerRecordStateUpdateEvent,
  RecorderTake,
  RecorderWaveformDelta,
  ResamplerStateUpdateEvent,
  ResamplerWaveformDelta,
  FileBrowserEntry,
  FileSearchResult,
  ProjectContentItem,
  AppInfo,
  AppLinkTarget,
  SamplePreviewUpdateEvent,
  SamplerPlaybackEvent,
  SampleWaveformWindow,
  SequencerAnchorUpdateEvent,
  DrumKitUpdateEvent,
  SyncState,
  TransportPositionEvent,
  TransportStateEvent,
  Arrangement,
  ArrangementView,
  ArrangementResult,
  ArrangementLiveEvent,
  ArrangementRecordingEvent,
  WindowMaximizeChangedEvent,
  ControlApiState,
  ExternalChangeEvent,
} from "@/types";

/** True inside the JUCE WebView, not a plain browser tab. */
export function isNativeHost(): boolean {
  return typeof window !== "undefined" && window.__JUCE__ !== undefined;
}

/**
 * Binds lazily: module scope would throw without the host.
 * Failure becomes a rejected promise.
 */
function native<TArgs extends unknown[], TResult>(
  name: string
): (...args: TArgs) => Promise<TResult> {
  let bound: ((...args: unknown[]) => Promise<unknown>) | undefined;

  return async (...args: TArgs) => {
    if (!isNativeHost()) {
      throw new Error(
        `Cannot call "${name}": not running inside the Loom native host.`
      );
    }
    bound ??= getNativeFunction(name);
    return (await bound(...args)) as TResult;
  };
}

const invalidId = 0;

/**
 * Adds a node under `parentGroupId`, 0 being root.
 * Returns a GraphDelta plus `newNodeId`, avoiding a refetch.
 * Bare 0 on unknown kind or bad args.
 */
export const addNode = native<
  [kind: PaletteNodeKind, x: number, y: number, parentGroupId: number],
  AddNodeResult
>("addNode");

/**
 * Removes a node as one undo step.
 * Deleting a Group deletes its contents. null on bad args.
 */
export const removeNode = native<[nodeId: number], GraphDelta | null>(
  "removeNode"
);

/** removeNode for a whole selection, as one undo step. */
export const removeNodes = native<[nodeIds: number[]], GraphDelta | null>("removeNodes");

/**
 * Dissolve: bridges the wires, then removes the node.
 * One undo step. Returns a delta plus `newEdgeId`.
 * null when refused.
 */
export const dissolveNode = native<
  [nodeId: number, fromNode: number, fromPort: number, toNode: number, toPort: number],
  (GraphDelta & { newEdgeId: number }) | null
>("dissolveNode");

/** Renames any node's box label. False if unknown. */
export const renameNode = native<[nodeId: number, name: string], boolean>(
  "renameNode"
);

/**
 * Sets a node's "#rrggbb" accent colour. Empty clears.
 * False if unknown.
 */
export const setNodeColor = native<[nodeId: number, color: string], boolean>(
  "setNodeColor"
);

/** Returns the new edge id, or 0 if rejected. */
export const connectEdge = native<
  [fromNode: number, fromPort: number, toNode: number, toPort: number],
  number
>("connectEdge");

export function edgeConnectSucceeded(edgeId: number): boolean {
  return edgeId !== invalidId;
}

export const disconnectEdge = native<[edgeId: number], boolean>("disconnectEdge");

export interface NodeMove {
  nodeId: number;
  x: number;
  y: number;
}

/**
 * Replaces `edgeId` with two legs through `nodeId`.
 * `moves` apply even when refused with null.
 * `joinNodeAdd` merges with the latest addNode undo step.
 */
export const spliceNodeOntoEdge = native<
  [
    nodeId: number,
    edgeId: number,
    inPort: number,
    outPort: number,
    moves: NodeMove[],
    joinNodeAdd: boolean,
  ],
  { firstEdgeId: number; secondEdgeId: number } | null | undefined
>("spliceNodeOntoEdge");

/** Resolves the node's fresh NodePatch descriptor, or false. */
export const addMixerInput = native<[nodeId: number], NodePatch | false>("addMixerInput");

/**
 * Removes an input and renumbers all later ones.
 * Ids derive from array position, unlike MidiSwitch.
 * False below 2 inputs or if unknown.
 * The patch's `edges` carry re-pointed wires.
 */
export const removeMixerInput = native<[nodeId: number, portId: number], NodePatch | false>("removeMixerInput");

/** Resolves the node's fresh NodePatch descriptor, or false. */
export const addAudioLoopTrack = native<[nodeId: number], NodePatch | false>("addAudioLoopTrack");

/**
 * Removes a track and renumbers later ones.
 * False if unknown or it is the last.
 * The patch's `edges` carry re-pointed wires.
 */
export const removeAudioLoopTrack = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeAudioLoopTrack",
);

/**
 * Replaces the whole track arrangement on every edit.
 * False for a non-AudioLoop node.
 */
export const setAudioLoopTracks = native<
  [nodeId: number, tracks: AudioLoopTrackDescriptor[], loopLengthBeats: number],
  boolean
>("setAudioLoopTracks");

export const renameMixerInput = native<[nodeId: number, portId: number, name: string], boolean>(
  "renameMixerInput",
);

export const setParam = native<
  [nodeId: number, paramId: number, value: number],
  boolean
>("setParam");

/** Arms record, starting on the next bar line. */
export const armRecordAtNextBar = native<[nodeId: number, paramId: number], boolean>("armRecordAtNextBar");

/** Like setParam, but audibly switches on the next bar. */
export const setMuteAtNextBar = native<[nodeId: number, paramId: number, muted: boolean], boolean>(
  "setMuteAtNextBar"
);

/**
 * Live audio only, with no undo.
 * Call per drag tick, then setParam once on release.
 */
export const previewParam = native<
  [nodeId: number, paramId: number, value: number],
  boolean
>("previewParam");

/** Call once on drag stop: one undo step per call. */
export const moveNode = native<[nodeId: number, x: number, y: number], boolean>(
  "moveNode"
);

/** One drag gesture, all dragged nodes, one undo step. */
export const moveNodes = native<[moves: NodeMove[]], boolean>("moveNodes");

/**
 * Full-fidelity clone, plugin state and sample included.
 * Returns the new id, or 0.
 */
export const duplicateNode = native<
  [nodeId: number, offsetX: number, offsetY: number],
  number
>("duplicateNode");

/**
 * Duplicates all ids as one undo step.
 * Keeps edges between them. Groups deep-copy.
 * `newNodeIds` follows request order, omitting failures.
 * `parentId` moves copies there, 0 is root.
 * Omitted keeps each original's parent.
 */
export const duplicateNodes = native<
  [nodeIds: number[], offsetX: number, offsetY: number, parentId?: number],
  DuplicateNodesResult | null
>("duplicateNodes");

// --- Node grouping ---

/**
 * Collapses members into a Group with empty I/O nodes.
 * Members may be Groups. One undo step.
 * Returns a delta plus `groupId`, or null.
 */
export const createGroup = native<
  [memberIds: number[], name: string],
  CreateGroupResult | null
>("createGroup");

/** Creates an empty Group at `(x, y)`. Always succeeds. */
export const createEmptyGroup = native<
  [x: number, y: number, parentGroupId: number],
  CreateGroupResult | null
>("createEmptyGroup");

/**
 * Promotes members one level and removes the Group.
 * Returns a delta, or null on failure.
 */
export const ungroupNode = native<[groupId: number], GraphDelta | null>("ungroupNode");

/** Renames a Group node's display label. False for an unknown/non-Group node. */
export const renameGroup = native<[groupId: number, name: string], boolean>(
  "renameGroup"
);

/**
 * Adds a Group I/O port, mirrored on the parent.
 * Returns a patch plus `portId`, or 0.
 */
export const addGroupPort = native<
  [ioNodeId: number, kind: PortKind, name: string],
  AddGroupPortResult | 0
>("addGroupPort");

/**
 * Removes a port from both copies, dropping wires.
 * Returns the same patch as addGroupPort, or false.
 */
export const removeGroupPort = native<
  [ioNodeId: number, portId: number],
  NodePatch | false
>("removeGroupPort");

/** Renames a port previously added via addGroupPort, on both copies. One undo step. */
export const renameGroupPort = native<
  [ioNodeId: number, portId: number, name: string],
  boolean
>("renameGroupPort");

/**
 * Mirrors a knob onto the parent Group, or removes it.
 * False if unknown, parentless or redundant.
 * `node` is the member, `extraNodes` the Group.
 */
export const setGroupParamExposed = native<
  [nodeId: number, paramId: number, enabled: boolean],
  NodePatch | false
>("setGroupParamExposed");

// --- Math node ---

/** Adds input N+1. False at 8 inputs. */
export const addMathInput = native<[nodeId: number], NodePatch | false>("addMathInput");

/** Removes the HIGHEST input. Nothing renumbers. False at 2. */
export const removeMathInput = native<[nodeId: number], NodePatch | false>("removeMathInput");

// --- MIDI Splitter node ---

/** Appends MIDI Out N+1. False at 8 outputs. */
export const addMidiSplitterOutput = native<[nodeId: number], NodePatch | false>("addMidiSplitterOutput");

/**
 * Removes one output. Later ones renumber, cables follow.
 * False at 2 outputs.
 */
export const removeMidiSplitterOutput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeMidiSplitterOutput",
);

// --- Macro node ---

/** Adds a knob and Control Out. False at 16. */
export const addMacroKnob = native<[nodeId: number], NodePatch | false>("addMacroKnob");

/**
 * Removes knob `knobIndex` and its edges. Index is 1-based.
 * False for the last knob.
 * Knobs above RENUMBER, edges too: use the returned patch.
 */
export const removeMacroKnob = native<
  [nodeId: number, knobIndex: number],
  NodePatch | false
>("removeMacroKnob");

/** Renames knob and its port together. */
export const renameMacroKnob = native<
  [nodeId: number, knobIndex: number, name: string],
  boolean
>("renameMacroKnob");

/** Renames a Macro node itself. False for an unknown/non-Macro node. */
export const renameMacroNode = native<
  [nodeId: number, name: string],
  boolean
>("renameMacroNode");

// --- Button Macro node ---

/** Adds a Control and Midi Out pair. False at 16. */
export const addButtonMacroButton = native<[nodeId: number], NodePatch | false>(
  "addButtonMacroButton"
);

/**
 * Removes a button and its edges. False for the last.
 * Button ids are permanent, never renumbered.
 */
export const removeButtonMacroButton = native<
  [nodeId: number, buttonId: number],
  NodePatch | false
>("removeButtonMacroButton");

/** Renames the button and its Control Out port. */
export const renameButtonMacroButton = native<
  [nodeId: number, buttonId: number, name: string],
  boolean
>("renameButtonMacroButton");

/**
 * Live only, no undo.
 * true on pointer-down, false on up or leave.
 */
export const pressButtonMacroButton = native<
  [nodeId: number, buttonId: number, down: boolean],
  boolean
>("pressButtonMacroButton");

/**
 * Replies with what the step changed.
 * `full` means refetch. False when refused.
 */
export type UndoRedoReply = (GraphDelta & { full: boolean }) | false;
export const undo = native<[], UndoRedoReply>("undo");
export const redo = native<[], UndoRedoReply>("redo");

export const getGraphState = native<[], GraphState>("getGraphState");

// getGraphState() without nodes and edges.
export const getSyncState = native<[], SyncState>("getSyncState");

// One node's patch, no other walk.
export const getNodePatch = native<[nodeId: number], NodePatch | false>("getNodePatch");

export const getEdgeState = native<[edgeId: number], EdgeSyncState | null>(
  "getEdgeState"
);

/** For the self-test panel and debugging. See ui/src/SelfTestPanel.tsx. */
export const dumpProjectXml = native<[], string>("dumpProjectXml");

/** Writes a line to loom.log, prefixed "[frontend]". Dev/debug only. */
export const logMessage = native<[string], boolean>("logMessage");

// --- Plugins ---

export const showPluginGui = native<[nodeId: number], boolean>("showPluginGui");
export const hidePluginGui = native<[nodeId: number], boolean>("hidePluginGui");

/** Shows or hides a param as a macro knob. */
export const mapParameter = native<[nodeId: number, paramId: number, exposed: boolean], NodePatch | false>(
  "mapParameter"
);

/** Every param of a plugin node as [id, name]. Descriptors carry only the exposed ones. */
export const getPluginParamList = native<[nodeId: number], [number, string][]>("getPluginParamList");

/**
 * Toggles a plugin's secondary input bus.
 * False for bus 0 or a rejected layout.
 */
export const setPluginBusEnabled = native<
  [nodeId: number, busIndex: number, enabled: boolean],
  NodePatch | false
>("setPluginBusEnabled");

// --- Modulation system ---

/**
 * Creates or removes a modulation input port for a param.
 * False for stepped, unknown or redundant.
 */
export const setControlTarget = native<
  [nodeId: number, paramId: number, enabled: boolean],
  NodePatch | false
>("setControlTarget");

/** Sets a Control edge's depth, clamped to [-1, 1]. Undoable. */
export const setEdgeAmount = native<[edgeId: number, amount: number], boolean>(
  "setEdgeAmount"
);

/** Live half of setEdgeAmount, for drag ticks. */
export const previewEdgeAmount = native<[edgeId: number, amount: number], boolean>(
  "previewEdgeAmount"
);

/** Sets a Control edge's polarity. Undoable. See EdgeDescriptor.unipolar. */
export const setEdgeUnipolar = native<[edgeId: number, unipolar: boolean], boolean>(
  "setEdgeUnipolar"
);

// --- Plugin catalogue and settings ---

/** Configured plugin folders, scanned at startup and on edit. */
export const getPluginFolders = native<[], string[]>("getPluginFolders");

/** Persists folders and starts a sweep. See PluginDirectoryScanner. */
export const setPluginFolders = native<[folders: string[]], boolean>("setPluginFolders");

/** Existing standard plugin folders not yet listed. */
export const getSuggestedPluginFolders = native<[], string[]>("getSuggestedPluginFolders");

/** Files the last sweep could not scan. */
export const getFailedPlugins = native<[], FailedPluginScan[]>("getFailedPlugins");

/** Starts a sweep that rescans failed files too. */
export const retryFailedPluginScans = native<[], boolean>("retryFailedPluginScans");

/** Native folder chooser for "Add Folder...". Null on cancel. */
export const browsePluginFolder = native<[], string | null>("browsePluginFolder");

/** The sweep's in-memory catalogue, listed by the plugin picker. */
export const getAvailablePlugins = native<[], AvailablePluginDescriptor[]>("getAvailablePlugins");

/** The arrangement panel's height, zoom and fullscreen, machine-level. */
export const getArrangementView = native<[], ArrangementView>("getArrangementView");
export const setArrangementView = native<[view: ArrangementView], boolean>("setArrangementView");

export const getMeterIntensity = native<[], number>("getMeterIntensity");

/** Clamped to [0, 2]. See AppSettings::setMeterIntensity. */
export const setMeterIntensity = native<[value: number], boolean>("setMeterIntensity");

// --- Settings panel, Visual tab ---

export const getVisualSettings = native<[], VisualSettings>("getVisualSettings");

/** Partial update; returns the resulting full settings. pageZoom is clamped server-side. */
export const setVisualSettings = native<[settings: Partial<VisualSettings>], VisualSettings>("setVisualSettings");

// --- Settings panel, General tab ---

/** Default tempo and autosave. See AppSettings' own comments. */
export const getGeneralSettings = native<[], GeneralSettings>("getGeneralSettings");

/** Partial update; returns the resulting full settings. Values are clamped server-side. */
export const setGeneralSettings = native<[settings: Partial<GeneralSettings>], GeneralSettings>(
  "setGeneralSettings"
);

/** Debug overlay snapshot, polled only while it's on. */
export const getDebugStats = native<[], DebugStats>("getDebugStats");

/**
 * What the canvas sees. Bulky readouts skip the rest.
 * `null` means send everything, also the startup state.
 */
export const setLiveVisibility = native<[visibility: { nodes: number[]; edges: number[] } | null], boolean>(
  "setLiveVisibility"
);

/** Fields depend on kind. Audio levels are linear, 1 = 0 dBFS. */
export type EdgeLevel =
  | {
      edgeId: number;
      kind: "audio";
      level: number;
      rms: number;
      peakL: number;
      peakR: number;
      truePeakL: number;
      truePeakR: number;
      clips: number;   // running count since load
    }
  | { edgeId: number; kind: "control"; control: number }
  | { edgeId: number; kind: "midi"; lastNote: number };

/** Every edge's meter now, ignoring canvas visibility. For the Control API. */
export const getEdgeLevels = native<[], EdgeLevel[]>("getEdgeLevels");

/** Every modulated param now, ignoring canvas visibility. Rows are [node, param, value]. */
export const getModulatedValues = native<[], [number, number, number][]>("getModulatedValues");

export interface NodePortRow {
  id: number;
  name: string;
  kind: "audio" | "midi" | "control";
  direction: "in" | "out";
  paramId?: number;   // Control inputs: the param they modulate
}

/** One node's ports, compactly. For the Control API. False if no node. */
export const getNodePorts = native<[nodeId: number], NodePortRow[] | false>("getNodePorts");

// --- Audio output/driver settings ---

/** Driver types, plus the current type's devices, rates and buffers. */
export const getAudioDeviceOptions = native<[], AudioDeviceOptions>("getAudioDeviceOptions");

/** The actually open device setup, not just persisted settings. */
export const getAudioDeviceSettings = native<[], AudioDeviceSettings>("getAudioDeviceSettings");

/**
 * Applies a partial device change immediately.
 * Persisted only on success. `error` explains failure.
 */
export const setAudioDeviceSettings = native<
  [
    settings: Partial<
      Pick<
        AudioDeviceSettings,
        | "deviceType"
        | "outputDeviceName"
        | "inputDeviceName"
        | "sampleRate"
        | "bufferSize"
        | "modulationBlockSize"
        | "audioThreads"
      >
    >,
  ],
  { ok: boolean; error?: string }
>("setAudioDeviceSettings");

// --- MIDI input device selection ---

/** All MIDI inputs, plus the open identifier, maybe empty. */
export const getMidiDeviceOptions = native<[], MidiDeviceOptions>("getMidiDeviceOptions");

/** Empty identifier closes the device. Persists on success. */
export const setMidiInputDevice = native<[identifier: string], { ok: boolean; error?: string }>(
  "setMidiInputDevice"
);

/**
 * Picks a Piano Input node's device. "" means None.
 * Saved in the project, independent of Settings > MIDI.
 * `error` is set only when `ok` is false.
 */
export const setPianoInputDevice = native<
  [nodeId: number, identifier: string],
  { ok: boolean; error?: string }
>("setPianoInputDevice");

/**
 * Like setPianoInputDevice, but opens in the background.
 * `superseded`: a newer pick or removal owns the outcome.
 */
export const setMidiOutputDevice = native<
  [nodeId: number, identifier: string],
  { ok: boolean; error?: string; superseded?: boolean }
>("setMidiOutputDevice");

// --- MIDI Learn: capture, routing, depth ---

/** Learns the next CC, note or bend for `(nodeId, paramId)`. */
export const startMidiLearn = native<[nodeId: number, paramId: number], boolean>("startMidiLearn");

/** Binds to a switch input's port id. */
export const startMidiLearnForSwitchInput = native<[nodeId: number, portId: number], boolean>(
  "startMidiLearnForSwitchInput"
);

/** Binds to a button's Control Out port. Always momentary. */
export const startMidiLearnForButtonMacro = native<[nodeId: number, portId: number], boolean>(
  "startMidiLearnForButtonMacro"
);

/** Binds to a Drum Kit pad. Velocity sensitive, always momentary. */
export const startMidiLearnForDrumPad = native<[nodeId: number, pad: number], boolean>("startMidiLearnForDrumPad");

/** Cancels an in-progress learn with no mapping created. Always succeeds. */
export const cancelMidiLearn = native<[], boolean>("cancelMidiLearn");

/** All captured MIDI mappings, persisted in the project file. */
export const getMidiMappings = native<[], MidiMapping[]>("getMidiMappings");

/** Depth in [-1, 1], undo-tracked. Unknown id is a no-op. */
export const setMidiMappingAmount = native<[mappingId: number, amount: number], boolean>("setMidiMappingAmount");

/** Live half of setMidiMappingAmount. No undo, no save. */
export const previewMidiMappingAmount = native<[mappingId: number, amount: number], boolean>(
  "previewMidiMappingAmount"
);

/** Sets a mapping's unipolar toggle, like setEdgeUnipolar. Undoable. */
export const setMidiMappingUnipolar = native<[mappingId: number, unipolar: boolean], boolean>(
  "setMidiMappingUnipolar"
);

/** Takeover mode, stepped targets only. Undo-tracked. */
export const setMidiMappingTakeoverMode = native<[mappingId: number, mode: MidiTakeoverMode], boolean>(
  "setMidiMappingTakeoverMode"
);

/** Marks a CC as a relative encoder. Undo-tracked. */
export const setMidiMappingRelative = native<[mappingId: number, relative: boolean], boolean>(
  "setMidiMappingRelative"
);

/** Marks a note mapping momentary. Undo-tracked. */
export const setMidiMappingMomentary = native<[mappingId: number, momentary: boolean], boolean>(
  "setMidiMappingMomentary"
);

/** Erases a mapping. Undo-tracked. */
export const removeMidiMapping = native<[mappingId: number], boolean>("removeMidiMapping");

/** Rebinds a mapping's source, keeping id, target and depth. */
export const startMidiRelearn = native<[mappingId: number], boolean>("startMidiRelearn");

// --- File folders + browser/preview ---

/** Folders browsed by the Files tab and Sampler picker. */
export const getFileFolders = native<[], string[]>("getFileFolders");

/** Persists the list. No sweep, unlike setPluginFolders. */
export const setFileFolders = native<[folders: string[]], boolean>("setFileFolders");

/** Folder chooser for Settings > Files. Null on cancel. */
export const browseFileFolder = native<[], string | null>("browseFileFolder");

/** One folder's contents, fresh. `""` is the virtual root. */
export const listFileFolder = native<[path: string, audioOnly: boolean], FileBrowserEntry[]>("listFileFolder");

/**
 * Recursive search, capped at 500 results, then `truncated`.
 * A new search resolves the old one as `cancelled`.
 */
export const searchFiles = native<[query: string], FileSearchResult>("searchFiles");

/** A .loomproj's nodes, read off-thread. Null if unreadable. */
export const listProjectContents = native<[path: string], ProjectContentItem[] | null>("listProjectContents");

/** MIDI file to new Piano Roll, one undo step. 0 if unparsable. */
export const addPianoRollFromMidi = native<
  [path: string, x: number, y: number, parentGroupId: number],
  AddNodeResult | 0
>("addPianoRollFromMidi");

/** Writes dropped MIDI bytes to a temp file. "" if not MIDI. */
export const stageDroppedMidi = native<[fileName: string, base64: string], string>("stageDroppedMidi");

/**
 * Copies nodes from a .loomproj, top-left at `(x, y)`.
 * Null if unreadable or nothing copied.
 */
export const importProjectNodes = native<
  [projectPath: string, nodeIds: number[], x: number, y: number, parentGroupId: number],
  DuplicateNodesResult | null
>("importProjectNodes");

/** Plays `path` from `startSeconds`. A held file only seeks. */
export const previewSample = native<[path: string, startSeconds?: number], boolean>("previewSample");

/** Stops previewSample() with a ramp, not a hard cut. */
export const stopPreviewSample = native<[], boolean>("stopPreviewSample");

/** loadSample() with a known path, so no chooser. */
export const loadSampleAtPath = native<[nodeId: number, path: string, joinNodeAdd: boolean], NodePatch | false>(
  "loadSampleAtPath"
);

/**
 * Loads a plugin into an empty node.
 * Off the message thread, so may take seconds.
 * `joinNodeAdd` merges with the latest addNode undo step.
 */
export const instantiatePlugin = native<
  [nodeId: number, pluginId: string, sandboxed: boolean, joinNodeAdd: boolean],
  PluginLoadResult
>("instantiatePlugin");

/** Stars a plugin by catalogue id. Favorites sort first. */
export const setPluginFavorite = native<[pluginId: string, favorite: boolean], boolean>(
  "setPluginFavorite"
);

// --- Out-of-process plugin sandboxing ---

/** Debug: kills the sandboxed node's child process. */
export const simulatePluginCrash = native<[nodeId: number], boolean>("simulatePluginCrash");

/** Reloads a crashed node with prior params. Patch or false. */
export const restartPlugin = native<[nodeId: number], NodePatch | false>("restartPlugin");

// --- Persistence ---

/**
 * Save goes to the current file, else a chooser.
 * `saveAs` always asks. False on cancel or failure.
 */
export const saveProject = native<[saveAs?: boolean], boolean>("saveProject");

/** Saves to an absolute path, no dialog. Adds .loomproj. For the Control API. */
export const saveProjectToPath = native<[path: string], boolean>("saveProjectToPath");

/**
 * Shows a chooser, then asks first if dirty.
 * The project-opened push refreshes. False if nothing was picked.
 */
export const loadProject = native<[], boolean>("loadProject");

/** Fresh project, discarding the current one without asking. */
export const newProject = native<[], boolean>("newProject");

/** Built-in example names, sorted. */
export const listExamples = native<[], string[]>("listExamples");

/**
 * Loads an example as untitled. The caller confirms first.
 * False if unknown or rendering.
 */
export const openExample = native<[name: string], boolean>("openExample");

export interface RecentProject {
  path: string;
  name: string;
}

/** Newest first, existing files only. */
export const listRecentProjects = native<[], RecentProject[]>("listRecentProjects");

/**
 * Asks first if dirty. The project-opened push refreshes.
 * False if missing or rendering.
 */
export const openRecentProject = native<[path: string], boolean>("openRecentProject");

export const clearRecentProjects = native<[], boolean>("clearRecentProjects");

/** Help > About info. */
export const getAppInfo = native<[], AppInfo>("getAppInfo");

/** Opens a fixed link. The page never passes a URL. */
export const openAppLink = native<[target: AppLinkTarget], boolean>("openAppLink");

/**
 * Answers project-open-request. true loads, false drops.
 * The project-opened push drives the refresh.
 */
export const resolvePendingProjectOpen = native<[accepted: boolean], boolean>("resolvePendingProjectOpen");

// --- M10 ---

/** Replaces a PianoRoll pattern. See ProjectController::setPianoRollNotes. */
export const setPianoRollNotes = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  boolean
>("setPianoRollNotes");

/** Replaces CC, bend and mod lanes. Returns the node's patch. */
export const setPianoRollLanes = native<[nodeId: number, lanes: PianoRollLane[]], NodePatch | false>("setPianoRollLanes");

/** Audition note on or off now. Velocity 0..1. */
export const previewPianoRollNote = native<[nodeId: number, pitch: number, velocity: number, on: boolean], boolean>(
  "previewPianoRollNote"
);

/** Releases every audition note the node is holding. */
export const releasePianoRollPreviews = native<[nodeId: number], boolean>("releasePianoRollPreviews");

/** Step input: new note-ons and held keys. */
export const takePianoRollInputNotes = native<
  [nodeId: number],
  { notes: { pitch: number; velocity: number }[]; held: number }
>("takePianoRollInputNotes");

/**
 * Imports a MIDI file into a PianoRoll.
 * A `path` skips the dialog. False on cancel or failure.
 */
export const importPianoRollMidi = native<[nodeId: number, path?: string], NodePatch | false>(
  "importPianoRollMidi"
);

/** Exports the pattern as MIDI. False on cancel or failure. */
export const exportPianoRollMidi = native<[nodeId: number], boolean>("exportPianoRollMidi");

/** Pitch is absolute MIDI, clamped to C3 ±36. */
export const setSequencerSteps = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  { ok: boolean; clampedPitches: number } | false
>("setSequencerSteps");

/** `rateIndex` indexes NOTE_DIVISIONS_BEATS. The pattern rescales. */
export const setSequencerRate = native<[nodeId: number, rateIndex: number], boolean>("setSequencerRate");

/**
 * One hit per note: pitch 36..51, one step long.
 * false if off-grid, duplicate or bad pitch.
 */
export const setDrumPatternSteps = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  boolean
>("setDrumPatternSteps");

/** Changes Rate, rescaling hits. */
export const setDrumPatternRate = native<[nodeId: number, rateIndex: number], boolean>("setDrumPatternRate");

/** Loads one file onto a Drum Kit pad, see ProjectController::loadDrumPadSample. */
export const loadDrumPadSample = native<[nodeId: number, pad: number, path: string], NodePatch | false>(
  "loadDrumPadSample"
);

/** Fills empty pads from `pad` up. `skipped` counts leftovers. */
export const loadDrumPadSamples = native<
  [nodeId: number, pad: number, paths: string[]],
  (NodePatch & { skipped: number }) | false
>("loadDrumPadSamples");

/** Native chooser for a pad. Extra files fill upward. */
export const chooseDrumPadSample = native<[nodeId: number, pad: number], (NodePatch & { skipped: number }) | false>(
  "chooseDrumPadSample"
);

/** Clears a pad's file and name, keeping its params. Removes its port when on Port. */
export const clearDrumPad = native<[nodeId: number, pad: number], NodePatch | false>("clearDrumPad");

/** Renames pad, params and port, one undo step. "" restores default. */
export const renameDrumPad = native<[nodeId: number, pad: number, name: string], NodePatch | false>("renameDrumPad");

/** Plays a pad's sample reversed, swapping the live buffer. */
export const setDrumPadReverse = native<[nodeId: number, pad: number, on: boolean], NodePatch | false>(
  "setDrumPadReverse"
);

/** True routes a pad to its port, false to main. */
export const setDrumPadOutput = native<[nodeId: number, pad: number, port: boolean], NodePatch | false>(
  "setDrumPadOutput"
);

/** Plays a pad even when stopped. Velocity 0..1. No undo. */
export const auditionDrumPad = native<[nodeId: number, pad: number, velocity: number, on: boolean], boolean>(
  "auditionDrumPad"
);

/** Type change, one undo step. Drops the old Type's mod ports. */
export const setDrumSynthType = native<[nodeId: number, type: number], NodePatch | false>("setDrumSynthType");

/** One hit at `note`, ignoring Listen. Velocity 0..1. No undo. */
/** Arms Chord Learn: -1 main shape, 0..7 a slot. Same target disarms. Returns the armed target, -2 off. */
export const armChordLearn = native<[nodeId: number, target: number], number>("armChordLearn");

export const auditionDrumSynth = native<[nodeId: number, note: number, velocity: number], boolean>(
  "auditionDrumSynth"
);

/** The current Type's hit at Root: min, max, rms per column. */
export interface DrumSynthPreview {
  durationMs: number;
  peaks: number[];
}
export const renderDrumSynthPreview = native<[nodeId: number, columns: number], DrumSynthPreview | false>(
  "renderDrumSynthPreview"
);

/**
 * Replaces steps, weights, mode and grid at once.
 * `mode`: 0 Manual, 1 Rotation, 2 Random.
 * Grid is a fraction of a beat.
 */
export const setMidiSwitchState = native<
  [
    nodeId: number,
    mode: number,
    gridNumerator: number,
    gridDenominator: number,
    rotation: MidiSwitchRotationStep[],
    weights: MidiSwitchInputWeight[],
  ],
  boolean
>("setMidiSwitchState");

/** Backend sorts and clamps. An empty array is a no-op. */
export const setCurveLfoPoints = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setCurveLfoPoints");

/**
 * Same contract as setCurveLfoPoints.
 * Only Waveform = Custom hears it.
 */
export const setOscillatorWaveform = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setOscillatorWaveform");

/**
 * 2 to 256 points, end points pinned at x 0/1.
 * False when refused. One undo step.
 */
export const setSaturationCurve = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setSaturationCurve");

/** Mode A's shape over -1..+1, for "Copy Mode A". */
export const getSaturationModeACurve = native<[nodeId: number, count: number], number[]>("getSaturationModeACurve");

/** Queues a manual switch at the next grid line. No undo. */
export const queueMidiSwitchInput = native<[nodeId: number, inputPort: number], boolean>(
  "queueMidiSwitchInput",
);

/** False at the 8-input cap or wrong kind. */
export const addMidiSwitchInput = native<[nodeId: number], NodePatch | false>("addMidiSwitchInput");

/**
 * Removes an input and its steps and weights.
 * False at 2 inputs.
 * Display names renumber, ids stay.
 */
export const removeMidiSwitchInput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeMidiSwitchInput",
);

/** setMidiSwitchState for AudioSwitch, same wire types. */
export const setAudioSwitchState = native<
  [
    nodeId: number,
    mode: number,
    gridNumerator: number,
    gridDenominator: number,
    rotation: MidiSwitchRotationStep[],
    weights: MidiSwitchInputWeight[],
  ],
  boolean
>("setAudioSwitchState");

/** Live only, no undo. */
export const queueAudioSwitchInput = native<[nodeId: number, inputPort: number], boolean>(
  "queueAudioSwitchInput",
);

/** False at 8 inputs or wrong kind. */
export const addAudioSwitchInput = native<[nodeId: number], NodePatch | false>("addAudioSwitchInput");

/** Display names renumber, ids stay. */
export const removeAudioSwitchInput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeAudioSwitchInput",
);

/** Empty name restores the default. Patch or false. */
export const renameSwitchInput = native<[nodeId: number, portId: number, name: string], NodePatch | false>(
  "renameSwitchInput",
);

/** Sets project tempo in BPM, clamped to [20, 300]. */
export const setTempo = native<[bpm: number], boolean>("setTempo");

// --- Transport play/stop ---

/** Starts the transport from where it is. */
export const play = native<[], boolean>("play");

/**
 * Stops and rewinds.
 * `changed` means a take landed. Patch or null.
 */
export const stop = native<[], StopResult>("stop");

/** Like stop(), but keeps the play head position. */
export const pause = native<[], StopResult>("pause");

/** Plays from the last stop or pause, unless seeked. */
export const resume = native<[], boolean>("resume");

/** Metronome state. Never exported. Per machine. */
export const getMetronomeEnabled = native<[], boolean>("getMetronomeEnabled");

/** Turns the click on or off. Resolves the live state afterwards. */
export const setMetronomeEnabled = native<[enabled: boolean], boolean>("setMetronomeEnabled");

// --- Song export, see SongExporter.h ---

export interface SongExportOptions {
  format: "wav" | "flac";
  bitDepth: 16 | 24 | 32;   // 32 = float, WAV only
  sampleRate: number;       // 0 = the audio device's rate
  startBeats: number;
  endBeats: number;
  tailSeconds: number;      // Rendered past range end, transport stopped.
  normalize: boolean;       // Peak normalize to -0.3 dBFS.
  dither: boolean;          // TPDF, 16-bit only.
}

export interface SongExportResult {
  ok: boolean;
  cancelled: boolean;       // the save dialog was dismissed, or Cancel was pressed
  error: string;
  path: string;             // written file, "" unless ok
  peakDb: number;           // of the rendered mix, before normalize
  seconds: number;
}

/**
 * Save dialog, then offline render with device detached.
 * Transport calls are refused meanwhile.
 */
export const exportSong = native<[options: SongExportOptions], SongExportResult>("exportSong");

/** exportSong to an absolute path, no dialog. Overwrites. For the Control API. */
export const exportSongToPath = native<[options: SongExportOptions, path: string], SongExportResult>("exportSongToPath");

/** Stops a running export. The pending exportSong call then resolves with cancelled true. */
export const cancelSongExport = native<[], boolean>("cancelSongExport");

export interface SongExportProgressEvent {
  active: boolean;
  progress: number;         // 0..1 across render and encode
  phase: "render" | "encode";
}

// --- Subgraph freeze: ProjectController::planFreeze, FreezeRenderer.h ---

export interface FreezeResult {
  ok: boolean;
  cancelled: boolean;
  error: string;
}

/**
 * Renders the node and its exclusive upstream into a loop.
 * `startBar` counts from 1. The caller resyncs.
 */
export const freezeNode = native<[nodeId: number, startBar: number, bars: number], FreezeResult>("freezeNode");

/** Stops a running freeze render. The pending freezeNode call resolves with cancelled true. */
export const cancelFreeze = native<[], boolean>("cancelFreeze");

/** Unfreezes the set `nodeId` is the target of. One undo step. False if it is not a target. */
export const unfreezeNode = native<[nodeId: number], boolean>("unfreezeNode");

export interface FreezeProgressEvent {
  active: boolean;
  nodeId: number;
  progress: number;         // 0..1
}

// --- Custom window chrome ---
// No OS title bar, so App.tsx's Toolbar needs these.

/** Minimises the window to the taskbar. */
export const minimizeWindow = native<[], boolean>("minimizeWindow");

/** Toggles maximised/restored and returns the new state. */
export const toggleMaximizeWindow = native<[], boolean>("toggleMaximizeWindow");

/** Initial icon state. The window starts maximised. */
export const isWindowMaximized = native<[], boolean>("isWindowMaximized");

const reportFrontendReady = native<[], boolean>("frontendReady");

/** The graph is fetched: closes the native splash. */
export const frontendReady = () =>
  new Promise<void>((resolve) => {
    // The splash must outlast the graph's first paint.
    // The timer covers throttled frames, which never fire.
    requestAnimationFrame(() => requestAnimationFrame(() => resolve()));
    setTimeout(resolve, 500);
  }).then(() => reportFrontendReady());

/** Quits like the OS close button. */
export const closeWindow = native<[], boolean>("closeWindow");

/** Call on header drag-region mousedown. Windows only. */
export const startWindowDrag = native<[], boolean>("startWindowDrag");

/** Warps the cursor at screen edges. True when warped. */
export const wrapCursorVertically = native<[], boolean>("wrapCursorVertically");

// --- M10 polish: Sampler ---

/** Chooser then load. The path never crosses. Patch or false. */
export const loadSample = native<[nodeId: number], NodePatch | false>("loadSample");

/**
 * Min/max peaks for a window of the file at `path`.
 * `endSeconds <= 0` means to the end.
 * `buckets` clamps to [16, 4096].
 * Re-decodes unless cached, so refetch only on change.
 * `ok` false: empty path or undecodable.
 * Keyed by path, since clips share files.
 */
export const getSampleWaveformWindow = native<
  [path: string, startSeconds: number, endSeconds: number, buckets: number],
  SampleWaveformWindow
>("getSampleWaveformWindow");

/**
 * In-progress take buckets after `sinceCount`, 0 for all.
 * Pulled, to keep bulk data off the 30Hz push.
 */
export const getRecorderWaveform = native<[nodeId: number, sinceCount: number], RecorderWaveformDelta>(
  "getRecorderWaveform",
);

/**
 * Takes oldest first, session only.
 * Refetch on mount and when recording ends.
 */
export const getRecorderTakeHistory = native<[nodeId: number], RecorderTake[]>("getRecorderTakeHistory");

/**
 * Save dialog, then copies the take.
 * `takeIndex` is oldest-first, not the display position.
 */
export const exportRecorderTake = native<[nodeId: number, takeIndex: number], boolean>("exportRecorderTake");

/** getRecorderTakeHistory for MidiRecorder. */
export const getMidiRecorderTakeHistory = native<[nodeId: number], MidiRecorderTake[]>(
  "getMidiRecorderTakeHistory",
);

/** Take to a new Piano Roll. Graph delta or 0. */
export const createPianoRollFromMidiRecorderTake = native<[nodeId: number, takeIndex: number], AddNodeResult | 0>(
  "createPianoRollFromMidiRecorderTake",
);

/** Exports a take as "Take N.mid". */
export const exportMidiRecorderTake = native<[nodeId: number, takeIndex: number], boolean>(
  "exportMidiRecorderTake",
);

/** Pull-based, like getRecorderWaveform. */
export const getResamplerWaveform = native<[nodeId: number, sinceCount: number], ResamplerWaveformDelta>(
  "getResamplerWaveform",
);

/**
 * Selects, loads and saves the playable section.
 * Resolves the node's patch, or false.
 */
export const setResamplerSection = native<[nodeId: number, index: number], NodePatch | false>("setResamplerSection");

/**
 * A stored section's decoded peaks.
 * Resolved by `(nodeId, index)`, never a raw path.
 */
export const getResamplerSectionWaveform = native<
  [nodeId: number, index: number, buckets: number],
  SampleWaveformWindow
>("getResamplerSectionWaveform");

/**
 * Upstream latency in ms, for the "Auto" button.
 * Already clamped to Start Offset's range.
 */
export const getResamplerAutoStartOffset = native<[nodeId: number], number>("getResamplerAutoStartOffset");

/** Removes the entry. The WAV stays for undo. */
export const deleteResamplerSection = native<[nodeId: number, index: number], NodePatch | false>("deleteResamplerSection");

/** Renames section `index`. See ProjectController::renameResamplerSection. */
export const renameResamplerSection = native<[nodeId: number, index: number, name: string], boolean>(
  "renameResamplerSection",
);

/** Fires or releases the voice. No undo, no params. */
export const triggerResamplerPlayback = native<[nodeId: number, on: boolean], void>("triggerResamplerPlayback");

/** replace=true converts. Delta plus newNodeId, or 0. */
export const convertResamplerToSampler = native<[nodeId: number, replace: boolean], AddNodeResult | 0>(
  "convertResamplerToSampler",
);

/** Save dialog, then copies the section file. */
export const exportResamplerSection = native<[nodeId: number, index: number], boolean>("exportResamplerSection");

export const setFileFavorite = native<[path: string, favorite: boolean], boolean>(
  "setFileFavorite"
);

// --- Node presets, a per-machine library ---

/**
 * Saves a node's state, named after the node.
 * `error` is set only when `ok` is false.
 */
export const savePreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("savePreset");

/** Saves the "default" preset, overwriting. New nodes load it. */
export const makeDefaultPreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("makeDefaultPreset");

/** A kind's presets, or one plugin's when `isPlugin`. */
export const listPresets = native<[groupKey: string, isPlugin: boolean], PresetEntry[]>("listPresets");

/** Renames the display name only. `path` never changes. */
export const renamePreset = native<[path: string, newName: string], boolean>("renamePreset");

/** Plain file delete. */
export const deletePreset = native<[path: string], boolean>("deletePreset");

/**
 * A curve library entry. Loading replaces points only.
 * `points` arrive sanitized: sorted, clamped, at least two.
 */
export interface CurvePresetEntry {
  name: string;
  path: string;
  points: CurveLfoPoint[];
}

/** Every curve preset, sorted by name, points included. */
export const listCurvePresets = native<[], CurvePresetEntry[]>("listCurvePresets");

/**
 * Overwrites a same-name preset, ignoring case.
 * `ok` false: empty name, under two points or failed write.
 */
export const saveCurvePreset = native<
  [name: string, points: CurveLfoPoint[]],
  { ok: boolean; name: string; path: string }
>("saveCurvePreset");

/** Deletes one curve preset. Refuses any path outside the curve folder. */
export const deleteCurvePreset = native<[path: string], boolean>("deleteCurvePreset");

/**
 * Node from a preset as one undo step.
 * Delta plus newNodeId, or 0.
 */
export const addNodeFromPreset = native<
  [presetPath: string, x: number, y: number, parentGroupId: number],
  AddNodeResult | 0
>("addNodeFromPreset");

// --- Group presets ---

/** Saves the group's entire contents. */
export const saveGroupPreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("saveGroupPreset");

/** Restores a group preset, one undo step. null if corrupt. */
export const addGroupFromPreset = native<
  [presetPath: string, x: number, y: number, parentGroupId: number],
  CreateGroupResult | null
>("addGroupFromPreset");

// --- Overview panel ---

/**
 * A plugin node's "Audio thread only" flag.
 * For plugins that misbehave on worker threads.
 */
export const setNodeAudioThreadOnly = native<[nodeId: number, audioThreadOnly: boolean], boolean>(
  "setNodeAudioThreadOnly"
);

export const setNodeInOverview = native<[nodeId: number, inOverview: boolean], boolean>(
  "setNodeInOverview"
);

// --- Arrangement panel, see ProjectController's arrangement section ---

/** The full, normalized arrangement. */
export const getArrangement = native<[], ArrangementResult>("getArrangement");

/**
 * Wholesale replace, one undo step.
 * Drags call it once on release. `ok` false: unchanged.
 */
export const setArrangement = native<[state: Arrangement], ArrangementResult>("setArrangement");

/** setArrangement plus Audio Loop tracks, one undo step. */
export const setArrangementAndAudioLoops = native<
  [state: Arrangement, edits: { nodeId: number; tracks: AudioLoopTrackDescriptor[]; loopLengthBeats: number }[]],
  ArrangementResult
>("setArrangementAndAudioLoops");

/** Requests a transport seek, in beats. Playing or stopped; no undo. */
export const seekTransport = native<[ppq: number], boolean>("seekTransport");

/** Reattaches a detached lane via Resume. No undo. */
export const resumeArrangementLane = native<[nodeId: number], boolean>("resumeArrangementLane");

/**
 * Adds or removes a knob's automation lane.
 * ok false: stepped, unknown, or limits.
 */
export const setParamInArrangement = native<[nodeId: number, paramId: number, inArrangement: boolean], ArrangementResult>(
  "setParamInArrangement"
);

/** Reattaches one automation lane a live knob move detached. */
export const resumeAutomationLane = native<[nodeId: number, paramId: number], boolean>("resumeAutomationLane");

/** Disarming mid-run commits. Arming leaves Live. */
export const setArrangementRecord = native<[armed: boolean], { armed: boolean; live: boolean }>("setArrangementRecord");

/**
 * Live: true ignores the arrangement during playback.
 * Saved, no undo. Going Live disarms Record.
 */
export const setArrangementLive = native<[live: boolean], { live: boolean; armed: boolean }>("setArrangementLive");

export const setNodeInArrangement = native<[nodeId: number, inArrangement: boolean], ArrangementResult>(
  "setNodeInArrangement"
);

/** Overview position, independent of the canvas position. */
export const setOverviewNodePosition = native<[nodeId: number, x: number, y: number], boolean>(
  "setOverviewNodePosition"
);

/** moveNodes' Overview counterpart: one undo step per gesture. */
export const setOverviewNodePositions = native<[moves: NodeMove[]], boolean>("setOverviewNodePositions");

/** Whole text body, committed once. False if not a note. */
export const setNoteText = native<[nodeId: number, text: string], boolean>("setNoteText");
// Tunnels. false when refused.
export const setTunnelChannel = native<[nodeId: number, channel: string], boolean>("setTunnelChannel");
export const renameTunnelChannel = native<[nodeId: number, name: string], boolean>("renameTunnelChannel");
export const setTunnelKind = native<[nodeId: number, kind: PortKind], boolean>("setTunnelKind");

/**
 * Font size and colour, one undo step.
 * Size clamps to [8, 48]. Colour is an opaque key.
 */
export const setNoteStyle = native<[nodeId: number, fontSize: number, color: string], boolean>(
  "setNoteStyle"
);

/** Resize commit. Clamped to [120, 2000]. */
export const setNoteSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setNoteSize"
);

/** Resize commit. Clamped to [120, 2000]. */
export const setMeterSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setMeterSize"
);

// Clears loudness, LRA and true-peak max. Not undoable.
export const resetMeterLoudness = native<[nodeId: number], boolean>("resetMeterLoudness");

/** Resize commit. Clamped to [240, 4000] x [190, 4000]. */
export const setPianoRollSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setPianoRollSize"
);

/** Grid scroll. View state, no undo. */
export const setPianoRollScroll = native<[nodeId: number, x: number, y: number], boolean>(
  "setPianoRollScroll"
);

/** Editor view JSON. View state, no undo. Empty clears. */
export const setEditorView = native<[nodeId: number, view: string], boolean>("setEditorView");

/** One entry of a coalesced tick. See PushEventBatch.h. */
interface TickBatchEntry {
  e: string;
  p: unknown;
}

// Batched subscribers: batches arrive under "tick-batch".
const batchedHandlers = new Map<string, Set<(payload: unknown) => void>>();
let batchSubscribed = false;

function ensureBatchSubscription(): void {
  if (batchSubscribed) return;
  batchSubscribed = true;

  window.__JUCE__!.backend.addEventListener("tick-batch", (payload) => {
    for (const entry of payload as TickBatchEntry[]) {
      const handlers = batchedHandlers.get(entry.e);
      if (handlers === undefined) continue;
      for (const handler of handlers) handler(entry.p);
    }
  });
}

/**
 * Subscribes to a C++ push event. No-op outside the host.
 * Listens on both direct and batched paths.
 * Each emission takes one, so delivery is exactly once.
 */
function onEvent<T>(eventId: string, handler: (payload: T) => void): () => void {
  if (!isNativeHost()) return () => {};

  // One throwing handler must not drop the others.
  const wrapped = (payload: unknown) => {
    try {
      handler(payload as T);
    } catch (err) {
      console.error(`Loom: "${eventId}" handler threw`, err);
    }
  };

  ensureBatchSubscription();
  let handlers = batchedHandlers.get(eventId);
  if (handlers === undefined) {
    handlers = new Set();
    batchedHandlers.set(eventId, handlers);
  }
  handlers.add(wrapped);

  const token = window.__JUCE__!.backend.addEventListener(eventId, wrapped);
  return () => {
    handlers.delete(wrapped);
    window.__JUCE__!.backend.removeEventListener(token);
  };
}

export const getControlApiState = native<[], ControlApiState>("getControlApiState");

/** Persists the setting. Returns the live state. */
export const setControlApiEnabled = native<[enabled: boolean], ControlApiState>("setControlApiEnabled");

/** Answers one ui.* request from ControlApiBridge. */
export const automationReply = native<
  [requestId: number, response: { ok: boolean; value?: unknown; error?: string }],
  boolean
>("automationReply");

/** Sends an event to API clients subscribed to it. */
export const automationEvent = native<[eventId: string, payload: unknown], boolean>("automationEvent");

export function onControlApiState(handler: (e: ControlApiState) => void): () => void {
  return onEvent("control-api-state", handler);
}

/** The audio device, its setup or the device list changed. See SettingsBridge::changeListenerCallback. */
export function onAudioDeviceChanged(handler: () => void): () => void {
  return onEvent("audio-device-changed", handler);
}

/** Once per tick in which API calls changed the project. */
export function onExternalChange(handler: (e: ExternalChangeEvent) => void): () => void {
  return onEvent("external-change", handler);
}

/** Plugin editor visibility changed. See ProjectController::setPluginGuiStateCallback. */
export function onPluginGuiState(handler: (e: PluginGuiStateEvent) => void): () => void {
  return onEvent("plugin-gui-state", handler);
}

/** ~30Hz: changed exposed plugin params. See ProjectController::syncPluginParams. */
export function onParamChanged(handler: (e: ParamChangedEvent) => void): () => void {
  return onEvent("param-changed", handler);
}

/** Sandbox crash state changed. See ProjectController::syncPluginCrashState. */
export function onPluginCrashed(handler: (e: PluginCrashedEvent) => void): () => void {
  return onEvent("plugin-crashed", handler);
}

/** Plugin sweep progress and completion. See PluginDirectoryScanner. */
export function onPluginScanProgress(handler: (e: PluginScanProgressEvent) => void): () => void {
  return onEvent("plugin-scan-progress", handler);
}

/** ~30Hz position in beats and seconds. See TransportBridge::pushTransportPositionEvent. */
export function onTransportPosition(handler: (e: TransportPositionEvent) => void): () => void {
  return onEvent("transport-position", handler);
}

/** Fires when the transport stopped without a user action: playback reached the end of the song. See BridgeContext::pushTransportState. */
export function onTransportState(handler: (e: TransportStateEvent) => void): () => void {
  return onEvent("transport-state", handler);
}

/** 30Hz while a song export runs, plus one { active: false } at the end. See ProjectBridge::pushSongExportProgressEvent. */
export function onSongExportProgress(handler: (e: SongExportProgressEvent) => void): () => void {
  return onEvent("song-export-progress", handler);
}

/** 30Hz while a freeze renders, plus one { active: false } at the end. See ProjectBridge::pushFreezeProgressEvent. */
export function onFreezeProgress(handler: (e: FreezeProgressEvent) => void): () => void {
  return onEvent("freeze-progress", handler);
}

/** Fires when the arrangement's live state changes: detached lanes, the segment in effect per lane. See TransportBridge::pushArrangementLiveEvent. */
export function onArrangementLive(handler: (e: ArrangementLiveEvent) => void): () => void {
  return onEvent("arrangement-live", handler);
}

/** Automation record: new take points at ~30Hz while running. Also on arm, commit or notice changes. See TransportBridge::pushArrangementRecordingEvent. */
export function onArrangementRecording(handler: (e: ArrangementRecordingEvent) => void): () => void {
  return onEvent("arrangement-recording", handler);
}

/** ~30Hz wired edge levels. See LiveStateBridge::pushMeterUpdateEvent. */
export function onMeterUpdate(handler: (e: MeterUpdateEvent) => void): () => void {
  return onEvent("meter-update", handler);
}

/** ~30Hz live modulated param values. See LiveStateBridge::pushModulationUpdateEvent. */
export function onModulationUpdate(handler: (e: ModulationUpdateEvent) => void): () => void {
  return onEvent("modulation-update", handler);
}

/** ~30Hz LFO cycle positions. See LiveStateBridge::pushLfoPhaseUpdateEvent. */
export function onLfoPhaseUpdate(handler: (e: LfoPhaseUpdateEvent) => void): () => void {
  return onEvent("lfo-phase-update", handler);
}

/** ~30Hz Envelope cycle positions. See LiveStateBridge::pushEnvelopePhaseUpdateEvent. */
export function onEnvelopePhaseUpdate(handler: (e: EnvelopePhaseUpdateEvent) => void): () => void {
  return onEvent("envelope-phase-update", handler);
}

/** ~30Hz CurveLfo cycle positions. See LiveStateBridge::pushCurveLfoPhaseUpdateEvent. */
export function onCurveLfoPhaseUpdate(handler: (e: CurveLfoPhaseUpdateEvent) => void): () => void {
  return onEvent("curve-lfo-phase-update", handler);
}

/** ~30Hz Noise scope windows. See LiveStateBridge::pushNoiseScopeUpdateEvent. */
export function onNoiseScopeUpdate(handler: (e: NoiseScopeUpdateEvent) => void): () => void {
  return onEvent("noise-scope-update", handler);
}

/** ~30Hz MidiSwitch active and pending inputs. See LiveStateBridge::pushMidiSwitchUpdateEvent. */
export function onMidiSwitchUpdate(handler: (e: MidiSwitchUpdateEvent) => void): () => void {
  return onEvent("midi-switch-update", handler);
}

/** AudioSwitch analogue of onMidiSwitchUpdate. See LiveStateBridge::pushAudioSwitchUpdateEvent. */
export function onAudioSwitchUpdate(handler: (e: AudioSwitchUpdateEvent) => void): () => void {
  return onEvent("audio-switch-update", handler);
}

/** ~30Hz Compressor gain reduction in dB. See LiveStateBridge::pushCompressorGainReductionEvent. */
export function onCompressorGainReductionUpdate(handler: (e: CompressorGainReductionUpdateEvent) => void): () => void {
  return onEvent("compressor-gain-reduction-update", handler);
}

/** ~30Hz Saturation peaks, Auto Gain, latency. See LiveStateBridge::pushSaturationStateEvent. */
export function onSaturationStateUpdate(handler: (e: SaturationStateUpdateEvent) => void): () => void {
  return onEvent("saturation-state-update", handler);
}

/** Saturation transfer curve changes. See LiveStateBridge::pushSaturationCurveEvent. */
export function onSaturationCurveUpdate(handler: (e: SaturationCurveUpdateEvent) => void): () => void {
  return onEvent("saturation-curve-update", handler);
}

/** ~30Hz low-res Filter input spectra. See LiveStateBridge::pushFilterSpectrumEvent. */
export function onFilterSpectrumUpdate(handler: (e: FilterSpectrumUpdateEvent) => void): () => void {
  return onEvent("filter-spectrum-update", handler);
}

/** ~15Hz post-EQ Parametric EQ spectra. See LiveStateBridge::pushParametricEqSpectrumEvent. */
export function onEqSpectrumUpdate(handler: (e: EqSpectrumUpdateEvent) => void): () => void {
  return onEvent("eq-spectrum-update", handler);
}

/** ~30Hz Vocoder band envelopes. See LiveStateBridge::pushVocoderBandEvent. */
export function onVocoderBandUpdate(handler: (e: VocoderBandUpdateEvent) => void): () => void {
  return onEvent("vocoder-band-update", handler);
}

/** ~30Hz Arpeggiator held notes and step. See LiveStateBridge::pushArpeggiatorStateEvent. */
export function onArpeggiatorStateUpdate(handler: (e: ArpeggiatorStateUpdateEvent) => void): () => void {
  return onEvent("arpeggiator-state-update", handler);
}

/** ~30Hz Chord output and slot. See LiveStateBridge::pushChordStateEvent. */
export function onChordStateUpdate(handler: (e: ChordStateUpdateEvent) => void): () => void {
  return onEvent("chord-state-update", handler);
}

/** ~30Hz MIDI Clock pulse LEDs. See LiveStateBridge::pushMidiClockLedEvent. */
export function onMidiClockLed(handler: (e: MidiClockLedEvent) => void): () => void {
  return onEvent("midi-clock-led", handler);
}

/** ~30Hz visible MIDI to Control outputs. See LiveStateBridge::pushMidiToControlEvent. */
export function onMidiToControlUpdate(handler: (e: MidiToControlUpdateEvent) => void): () => void {
  return onEvent("midi-to-control-update", handler);
}

/** ~30Hz new Note Ons, Transpose and Velocity. See LiveStateBridge::pushMidiNoteActivityEvent. */
export function onMidiNoteActivityUpdate(handler: (e: MidiNoteActivityUpdateEvent) => void): () => void {
  return onEvent("midi-note-activity-update", handler);
}

/** ~30Hz Looper transport states. See LiveStateBridge::pushLooperEvent. */
export function onLooperStateUpdate(handler: (e: LooperStateUpdateEvent) => void): () => void {
  return onEvent("looper-state-update", handler);
}

/** ~30Hz sounding Granular grains. See LiveStateBridge::pushGranularStateEvent. */
export function onGranularStateUpdate(handler: (e: GranularStateUpdateEvent) => void): () => void {
  return onEvent("granular-state-update", handler);
}

/** ~30Hz Pitch Tracker readings and hops. See LiveStateBridge::pushPitchTrackerStateEvent. */
export function onPitchTrackerStateUpdate(handler: (e: PitchTrackerStateUpdateEvent) => void): () => void {
  return onEvent("pitch-tracker-state-update", handler);
}

/** ~30Hz new Envelope Follower hops. See LiveStateBridge::pushEnvelopeFollowerEvent. */
export function onEnvelopeFollowerUpdate(handler: (e: EnvelopeFollowerUpdateEvent) => void): () => void {
  return onEvent("envelope-follower-update", handler);
}

/** ~30Hz visible Stereo Utility scopes. See LiveStateBridge::pushStereoUtilityEvent. */
export function onStereoUtilityUpdate(handler: (e: StereoUtilityUpdateEvent) => void): () => void {
  return onEvent("stereo-utility-update", handler);
}

/** ~30Hz Meter node readings. See LiveStateBridge::pushMeterNodeUpdateEvent. */
export function onMeterNodeUpdate(handler: (e: MeterNodeUpdateEvent) => void): () => void {
  return onEvent("meter-node-update", handler);
}

/** ~30Hz Recorder state, time and levels. See LiveStateBridge::pushRecorderStateEvent. */
export function onRecorderStateUpdate(handler: (e: RecorderStateUpdateEvent) => void): () => void {
  return onEvent("recorder-state-update", handler);
}

/** ~30Hz Hardware Input levels and presence. See LiveStateBridge::pushHardwareInputStateEvent. */
export function onHardwareInputStateUpdate(handler: (e: HardwareInputStateUpdateEvent) => void): () => void {
  return onEvent("hardware-input-state-update", handler);
}

/** ~30Hz Mixer record and waiting masks. See LiveStateBridge::pushMixerRecordStateEvent. */
export function onMixerRecordStateUpdate(handler: (e: MixerRecordStateUpdateEvent) => void): () => void {
  return onEvent("mixer-record-state-update", handler);
}

/** MidiRecorder analogue of onRecorderStateUpdate. See LiveStateBridge::pushMidiRecorderStateEvent. */
export function onMidiRecorderStateUpdate(handler: (e: MidiRecorderStateUpdateEvent) => void): () => void {
  return onEvent("midi-recorder-state-update", handler);
}

/** Resampler analogue of onRecorderStateUpdate. See LiveStateBridge::pushResamplerStateEvent. */
export function onResamplerStateUpdate(handler: (e: ResamplerStateUpdateEvent) => void): () => void {
  return onEvent("resampler-state-update", handler);
}

/** ~30Hz Sampler playhead positions. See LiveStateBridge::pushSamplerPlaybackEvent. */
export function onSamplerPlayback(handler: (e: SamplerPlaybackEvent) => void): () => void {
  return onEvent("sampler-playback", handler);
}

/** Preview file, playing flag, position. See FilesBridge::pushSamplePreviewEvent. */
export function onSamplePreviewUpdate(handler: (e: SamplePreviewUpdateEvent) => void): () => void {
  return onEvent("sample-preview-update", handler);
}

/** ~30Hz AudioLoop shared playheads. See LiveStateBridge::pushAudioLoopPlaybackEvent. */
export function onAudioLoopPlayback(handler: (e: AudioLoopPlaybackEvent) => void): () => void {
  return onEvent("audio-loop-playback", handler);
}

/** ~30Hz Sequencer pattern anchors. See LiveStateBridge::pushSequencerAnchorEvent. */
export function onSequencerAnchorUpdate(handler: (e: SequencerAnchorUpdateEvent) => void): () => void {
  return onEvent("sequencer-anchor-update", handler);
}

/** ~30Hz Drum Kit hits and playheads. See LiveStateBridge::pushDrumKitUpdateEvent. */
export function onDrumKitUpdate(handler: (e: DrumKitUpdateEvent) => void): () => void {
  return onEvent("drum-kit-update", handler);
}

/** Maximised state changes only. See WindowBridge::pushWindowMaximizeChangedEventIfChanged. */
export function onWindowMaximizeChanged(handler: (e: WindowMaximizeChangedEvent) => void): () => void {
  return onEvent("window-maximize-changed", handler);
}

/** ~30Hz MIDI Learn session state. See MidiBridge::pushMidiLearnStateEvent. */
export function onMidiLearnState(handler: (e: MidiLearnStateEvent) => void): () => void {
  return onEvent("midi-learn-state", handler);
}

/** ~30Hz recent controller activity. See MidiBridge::pushMidiControllerUpdateEvent. */
export function onMidiControllerUpdate(handler: (e: MidiControllerUpdateEvent) => void): () => void {
  return onEvent("midi-controller-update", handler);
}

/** Device list changed. Event-driven, not polled. */
export function onMidiDeviceUpdate(handler: (e: MidiDeviceOptions) => void): () => void {
  return onEvent("midi-device-update", handler);
}

/** Shell-open load attempt finished. See ProjectBridge::loadProjectFromShellFile. */
export function onProjectOpened(handler: (e: ProjectOpenedEvent) => void): () => void {
  return onEvent("project-opened", handler);
}

/** Shell open needs discard confirmation. See ProjectBridge::openProjectFileFromShell. */
export function onProjectOpenRequest(handler: (e: ProjectOpenRequestEvent) => void): () => void {
  return onEvent("project-open-request", handler);
}

// --- Settings > Sync: Link and MIDI clock ---

export type SyncSource = "internal" | "link" | "midiClock";

/** "sync-state": what leads the tempo and how it is doing. Pushed when it changes. */
export interface ExternalSyncState {
  source: SyncSource;
  /** Source's song tempo. 0 means project tempo applies. */
  tempo: number;
  linkPeers: number;
  linkPlaying: boolean;
  midiInputOpen: boolean;
  /** MIDI clock pulses are arriving. */
  midiReceiving: boolean;
  /** The MIDI master is between Start and Stop. */
  midiRunning: boolean;
}

export interface SyncSettings {
  /** false when the MIDI clock device would not open. */
  ok: boolean;
  source: SyncSource;
  linkStartStopSync: boolean;
  /** A MIDI input identifier from getMidiDeviceOptions(), "" for none. */
  midiClockInput: string;
  state: ExternalSyncState;
}

export const getSyncSettings = native<[], SyncSettings>("getSyncSettings");

/** Partial update; returns the resulting full settings. */
export const setSyncSettings = native<
  [settings: Partial<Pick<SyncSettings, "source" | "linkStartStopSync" | "midiClockInput">>],
  SyncSettings
>("setSyncSettings");

export function onSyncState(handler: (e: ExternalSyncState) => void): () => void {
  return onEvent("sync-state", handler);
}
