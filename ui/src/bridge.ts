/**
 * Typed bridge to the C++ backend.
 *
 * Every call goes through JUCE's own `getNativeFunction`, which handles the
 * promise plumbing (invoke id, completion event, resolution) for us. There is
 * deliberately no hand-rolled request-id map or timeout here — JUCE already
 * ships that, and duplicating it was the mistake documented in
 * docs/juce-webview-bridge.md.
 *
 * Each function must have a matching `withNativeFunction(name, ...)`
 * registration in Source/App/Bridge/*Bridge.cpp — that file, plus types.ts, is
 * the other half of the contract these signatures describe.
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
} from "@/types";

/** True when running inside the JUCE WebView rather than a plain browser tab. */
export function isNativeHost(): boolean {
  return typeof window !== "undefined" && window.__JUCE__ !== undefined;
}

/**
 * Binds a native function lazily.
 *
 * `getNativeFunction` reads `window.__JUCE__` at call time, so binding at
 * module scope would throw when the bundle is evaluated in a plain browser
 * (`npm run dev` without the native host). Deferring keeps the module
 * importable either way and turns the failure into a rejected promise.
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
 * Adds a node of the given kind at the given canvas position, as a member
 * of `parentGroupId` (0 = project root) — see store.ts's `groupViewStack`,
 * the source for this argument: a palette drop while the user is currently
 * viewing inside a group lands as a member of it, not always at root.
 * Returns a GraphDelta whose `addedNodes` carries the new node's full
 * descriptor, plus `newNodeId` — so store.ts can patch its local state via
 * applyGraphDelta() instead of a full getGraphState() refetch (seconds of
 * frozen UI on a heavy-plugin graph). Same shape duplicateNodes returns.
 * `newNodeId` is 0 / the delta is a bare `0` on unknown kind or bad args.
 */
export const addNode = native<
  [kind: PaletteNodeKind, x: number, y: number, parentGroupId: number],
  AddNodeResult
>("addNode");

/**
 * Removes a node, as one undo step. Returns a GraphDelta describing exactly
 * what changed — always including the removed node's own id in
 * `removedNodeIds`, plus (for a Group) every node that was inside it,
 * nested groups included, plus any edge that was touching whatever got
 * removed — see GraphBridge::handleRemoveNode. Deleting a Group deletes
 * its contents; `ungroupNode` below is the call that keeps them. null on
 * bad args.
 */
export const removeNode = native<[nodeId: number], GraphDelta | null>(
  "removeNode"
);

/**
 * Dissolve (Ctrl+X), as one undo step: wires fromNode/fromPort to
 * toNode/toPort, then removes `nodeId` with its other wires. Returns
 * removeNode's GraphDelta, whose addedEdges holds the bridging wire, plus
 * `newEdgeId`. null when refused: frozen node, or the wire is rejected. See
 * ProjectController::dissolveNode.
 */
export const dissolveNode = native<
  [nodeId: number, fromNode: number, fromPort: number, toNode: number, toPort: number],
  (GraphDelta & { newEdgeId: number }) | null
>("dissolveNode");

/**
 * Renames any node's own display box label (NodeDescriptor::name), as one
 * undo step — the general-purpose counterpart of renameGroup below, which
 * predates this and keeps its own Group-only check. False for an unknown
 * node id.
 */
export const renameNode = native<[nodeId: number, name: string], boolean>(
  "renameNode"
);

/**
 * Sets/clears any node's own background accent color (NodeDescriptor::
 * nodeColor), as one undo step — the canvas context menu's "Color" submenu.
 * `color` is a literal hex string ("#rrggbb"); an empty string clears it back
 * to the default look. False for an unknown node id.
 */
export const setNodeColor = native<[nodeId: number, color: string], boolean>(
  "setNodeColor"
);

/**
 * Connects an output port to an input port. Returns the new edge id, or 0 if
 * the backend rejected the connection (unknown node/port, wrong direction,
 * incompatible port kinds — see GraphModel::connect in Source/Graph/GraphModel.h).
 */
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
 * "Drop node on wire", as one undo step: replaces `edgeId` with two legs
 * through `nodeId`, plus the drag's `moves`. `moves` still apply when the
 * splice is refused (null). `joinNodeAdd` joins the node's addNode undo step
 * if it is still the latest, for a node the same drop just created. See
 * ProjectController::spliceNodeOntoEdge.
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

/**
 * Explicit +/- input buttons pass: adds one Mixer input pair, as one undo
 * step. False for an unknown/non-Mixer node or one already at the 16-input
 * cap — see GraphModel::addMixerInput. Connecting into a Mixer's last free
 * input no longer mints a new one as a side effect of connectEdge.
 */
/** Resolves the node's fresh descriptor (NodePatch), or false. */
export const addMixerInput = native<[nodeId: number], NodePatch | false>("addMixerInput");

/**
 * Removes audio input `portId`, as one undo step. Unlike
 * removeMidiSwitchInput (ids are permanent, only display names renumber),
 * this fully renumbers every surviving input after the removed one — new
 * port/Level/Mute ids, new live channel pair — since a Mixer input's id and
 * live channel are derived from array position, not the port's own id (see
 * GraphModel::removeMixerInput). False for an unknown node/port id or a
 * node already at the 2-input floor. On success resolves a NodePatch whose
 * `edges` carry every surviving wire re-pointed at its input's new id.
 */
export const removeMixerInput = native<[nodeId: number, portId: number], NodePatch | false>("removeMixerInput");

/**
 * Renames audio input `portId`'s own port label (e.g. "Audio In 1" ->
 * "Kick"), as one undo step — see ProjectController::renameMixerInput.
 * Doesn't touch the paired Level/Mute params' own names. False for an
 * unknown node/port id or a non-Mixer node.
 */
/**
 * Explicit "+ Add Track" button — adds one AudioLoop track, as one undo
 * step. False for an unknown/non-AudioLoop node or one already at the
 * 32-track cap, or if the underlying AudioProcessor::addBus() itself
 * refuses — see GraphModel::addAudioLoopTrack.
 */
/** Resolves the node's fresh descriptor (NodePatch), or false. */
export const addAudioLoopTrack = native<[nodeId: number], NodePatch | false>("addAudioLoopTrack");

/**
 * Removes track `portId`, as one undo step. Renumbers every surviving
 * track's port id/name after it (see GraphModel::removeAudioLoopTrack —
 * same "array position, not the port's own id, is what the live channel
 * pair derives from" reasoning removeMixerInput's own doc comment gives).
 * False for an unknown node/port id or the node's last remaining track.
 * On success resolves a NodePatch whose `edges` carry every surviving wire
 * re-pointed at its track's new id.
 */
export const removeAudioLoopTrack = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeAudioLoopTrack",
);

/**
 * Overlay editor (AudioLoopEditor.tsx): replaces a node's whole track/clip
 * arrangement — used for every add/remove/move/trim/delete/length-change
 * edit alike, same "always resend the whole thing" shape setPianoRollNotes
 * below uses — see ProjectController::setAudioLoopTracks. False for an
 * unknown/non-AudioLoop node.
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

/**
 * Ctrl+click on a record-arm button (a Recorder's Arm, a Mixer channel's
 * Rec N): arms it, with its next take starting on the next bar line. See
 * ProjectController::armRecordAtNextBar. False for any other param.
 */
export const armRecordAtNextBar = native<[nodeId: number, paramId: number], boolean>("armRecordAtNextBar");

/**
 * Ctrl+click on a Mixer channel's Mute: sets it like setParam, but the
 * audible switch waits for the next bar line while transport plays. See
 * ProjectController::setMuteAtNextBar. False for any other param.
 */
export const setMuteAtNextBar = native<[nodeId: number, paramId: number, muted: boolean], boolean>(
  "setMuteAtNextBar"
);

/**
 * The live-audio-only half of setParam — updates the live processor and
 * GraphModel's descriptor but does not touch ProjectState/undo. Meant to be
 * called on every pointer-move tick of a knob drag so the parameter is
 * audible in real time; setParam is still what should run once on release
 * for the undo-tracked commit — see ProjectController::previewParam.
 */
export const previewParam = native<
  [nodeId: number, paramId: number, value: number],
  boolean
>("previewParam");

/**
 * Only call this once per drag gesture (on drag-stop), not per mouse-move
 * frame — matches ProjectController::moveNode's contract of one undo step
 * per call.
 */
export const moveNode = native<[nodeId: number, x: number, y: number], boolean>(
  "moveNode"
);

/** A whole drag gesture, every dragged node at once, as one undo step. */
export const moveNodes = native<[moves: NodeMove[]], boolean>("moveNodes");

/**
 * Classic node-editor "duplicate" (Blender's Shift+D) — a full-fidelity
 * clone of an existing node, offset by (offsetX, offsetY), as one undo step.
 * For a plugin node this clones its exact internal patch, not just its
 * exposed macro params; for a Sampler, its loaded sample file carries over
 * too — see ProjectController::duplicateNode. Returns the new node's id, or
 * 0 if `nodeId` doesn't exist.
 */
export const duplicateNode = native<
  [nodeId: number, offsetX: number, offsetY: number],
  number
>("duplicateNode");

/**
 * Batch form: duplicates every id in `nodeIds` as ONE undo step (not one per
 * node), and — unlike calling duplicateNode() once per id — also re-creates
 * any edge whose both endpoints are within `nodeIds`, so links between the
 * originals are preserved between their fresh copies too. A Group id in
 * `nodeIds` is deep-copied (every member, recursively) rather than left as
 * an empty shell — see ProjectController::duplicateNodes. Returns the new
 * ids in the same order as `nodeIds` as `newNodeIds` (an unknown/failed
 * source is simply omitted, so the result can be shorter), alongside a
 * GraphDelta covering both the new nodes' own full descriptors and any
 * edge re-created between them — see GraphBridge::handleDuplicateNodes.
 */
export const duplicateNodes = native<
  [nodeIds: number[], offsetX: number, offsetY: number],
  DuplicateNodesResult | null
>("duplicateNodes");

// --- Node grouping ---

/**
 * Collapses `memberIds` into one new Group node, auto-creating exactly one
 * Group Input and one Group Output as its children (both empty of ports
 * until addGroupPort() is called) — as one undo step. A member id may
 * itself already be a Group (nesting). Returns the new Group's id, or 0 if
 * `memberIds` is empty or names an unknown node — see
 * ProjectController::createGroup. Returns null in that failure case;
 * otherwise a GraphDelta (the new Group + its Group Input/Output, the
 * rewired boundary edges) plus `groupId` — see
 * GraphBridge::handleCreateGroup.
 */
export const createGroup = native<
  [memberIds: number[], name: string],
  CreateGroupResult | null
>("createGroup");

/**
 * The Palette's new "Group" entry, dragged as an empty row (no preset
 * path) — creates a brand-new EMPTY Group (its own Group Input/Output, no
 * members) directly at (x, y), rather than collapsing an existing
 * selection like createGroup() above — see ProjectController::
 * createEmptyGroup. Same GraphDelta-plus-groupId shape createGroup()
 * returns; always succeeds (there's no member list to reject).
 */
export const createEmptyGroup = native<
  [x: number, y: number, parentGroupId: number],
  CreateGroupResult | null
>("createEmptyGroup");

/**
 * Promotes an existing Group's ordinary members up one level (to the
 * group's own parent, not necessarily the root — nested groups stay
 * nested) and removes its own Group Input/Output children, as one undo
 * step — see ProjectController::ungroupNode. Returns a GraphDelta (the group
 * and its Group Input/Output in removedNodeIds, promoted members in
 * `reparented`) so the caller can patch instead of refetching; null on
 * failure. See GraphBridge::handleUngroupNode.
 */
export const ungroupNode = native<[groupId: number], GraphDelta | null>("ungroupNode");

/** Renames a Group node's display label. False for an unknown/non-Group node. */
export const renameGroup = native<[groupId: number, name: string], boolean>(
  "renameGroup"
);

/**
 * Adds one named, typed port to a Group Input or Group Output node, mirrored
 * onto the parent Group's own boundary ports too (direction flipped — see
 * ProjectController::addGroupPort). One undo step. Resolves a NodePatch over
 * the I/O node and its parent Group plus the new `portId`, or 0 if
 * `ioNodeId` isn't a Group Input/Output node.
 */
export const addGroupPort = native<
  [ioNodeId: number, kind: PortKind, name: string],
  AddGroupPortResult | 0
>("addGroupPort");

/**
 * Removes a port previously added via addGroupPort — from both the I/O
 * node's own list and the parent Group's mirrored copy, dropping whatever
 * edge was wired into either side. One undo step. Resolves the same
 * two-node NodePatch as addGroupPort, or false.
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
 * Exposes (enabled=true) or un-exposes (enabled=false) `nodeId`'s param
 * `paramId` as a mirrored knob directly on its parent Group's own box — the
 * "grp" button next to "mod" in ParamKnob. False for an unknown node/param,
 * a node with no valid parent Group, or a redundant enable/disable — see
 * ProjectController::setGroupParamExposed. On success resolves a NodePatch:
 * `node` carries the member's exposedToGroup flag, `extraNodes` the parent
 * Group with its new/removed mirror param.
 */
export const setGroupParamExposed = native<
  [nodeId: number, paramId: number, enabled: boolean],
  NodePatch | false
>("setGroupParamExposed");

// --- Math node ---

/**
 * Adds input N+1 (an "In N+1" knob plus its own Control In port) to a Math
 * node, as one undo step. False for an unknown/non-Math node or one already
 * at 8 inputs. Resolves the node's fresh descriptor (NodePatch).
 */
export const addMathInput = native<[nodeId: number], NodePatch | false>("addMathInput");

/**
 * Removes a Math node's HIGHEST input and any wire into it, as one undo
 * step. Nothing is renumbered. False for an unknown/non-Math node or one at
 * 2 inputs. Resolves the node's fresh descriptor (NodePatch).
 */
export const removeMathInput = native<[nodeId: number], NodePatch | false>("removeMathInput");

// --- MIDI Splitter node ---

/**
 * Appends MIDI Out N+1 (with its Key/Velocity/Channel params) to a MIDI
 * Splitter, as one undo step. False for an unknown/non-splitter node or one
 * already at 8 outputs. Resolves the node's fresh descriptor (NodePatch).
 */
export const addMidiSplitterOutput = native<[nodeId: number], NodePatch | false>("addMidiSplitterOutput");

/**
 * Removes one MIDI Splitter output as one undo step. Later outputs shift
 * down one (port and params renumber); their cables follow at the same edge
 * id, in the patch's `edges`. The removed output's cables land in
 * `removedEdgeIds`. False for an unknown node/port or one at 2 outputs.
 */
export const removeMidiSplitterOutput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeMidiSplitterOutput",
);

// --- Macro node ---

/**
 * Adds one knob (a 0..1 control plus its own Control Out port) to a Macro
 * node, as one undo step. False for an unknown/non-Macro node or one already
 * at 16 knobs — see ProjectController::addMacroKnob. Resolves the node's
 * fresh descriptor (NodePatch) on success.
 */
export const addMacroKnob = native<[nodeId: number], NodePatch | false>("addMacroKnob");

/**
 * Removes knob `knobIndex` (1-based) from a Macro node, dropping any
 * modulation edge wired out of it. One undo step. False for an unknown
 * node/index or for the node's last remaining knob (a Macro always keeps at
 * least one). NOTE: this RENUMBERS the knobs above the removed one — a
 * Macro's knob ids are dense and positional. Resolves the node's fresh
 * descriptor (NodePatch) rather than letting the caller assume ids survived.
 */
export const removeMacroKnob = native<
  [nodeId: number, knobIndex: number],
  NodePatch | false
>("removeMacroKnob");

/**
 * Renames knob `knobIndex` (1-based) — both the knob's own label and its
 * matching Control Out port's, kept in lockstep. One undo step.
 */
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

/**
 * Adds one button (a Control Out + Midi Out port pair) to a Button Macro
 * node, as one undo step. False for an unknown/non-ButtonMacro node or one
 * already at 16 buttons — see ProjectController::addButtonMacroButton.
 * Resolves the node's fresh descriptor (NodePatch) on success.
 */
export const addButtonMacroButton = native<[nodeId: number], NodePatch | false>(
  "addButtonMacroButton"
);

/**
 * Removes button `buttonId` from a Button Macro node, dropping any
 * modulation/MIDI edge wired out of either of its two ports. One undo step.
 * False for an unknown node/id or for the node's last remaining button (a
 * Button Macro always keeps at least one). NOTE: unlike removeMacroKnob,
 * this never renumbers a surviving button's id — a button's id is
 * permanent for its own lifetime. Resolves the node's fresh descriptor
 * (NodePatch) on success.
 */
export const removeButtonMacroButton = native<
  [nodeId: number, buttonId: number],
  NodePatch | false
>("removeButtonMacroButton");

/**
 * Renames button `buttonId` — both the button's own label and its Control
 * Out port's, kept in lockstep (its Midi Out port keeps its own
 * "(MIDI)"-suffixed name). One undo step.
 */
export const renameButtonMacroButton = native<
  [nodeId: number, buttonId: number, name: string],
  boolean
>("renameButtonMacroButton");

/**
 * Writes `down` straight into button `buttonId`'s own live processor —
 * live-audio-only, no undo transaction, the same operational contract
 * queueMidiSwitchInput follows. `down` = true on pointer-down, false on
 * pointer-up/pointer-leave.
 */
export const pressButtonMacroButton = native<
  [nodeId: number, buttonId: number, down: boolean],
  boolean
>("pressButtonMacroButton");

/**
 * Undo/redo reply with what the step changed (GraphBridge::undoRedoReply):
 * a GraphDelta whose updatedNodes and replaced edges are everything the step
 * touched in place. `full` means the backend rebuilt the whole graph, so
 * refetch it. False when refused (an offline render is running).
 */
export type UndoRedoReply = (GraphDelta & { full: boolean }) | false;
export const undo = native<[], UndoRedoReply>("undo");
export const redo = native<[], UndoRedoReply>("redo");

export const getGraphState = native<[], GraphState>("getGraphState");

// Lightweight counterpart to getGraphState() — canUndo/canRedo/tempo/
// isPlaying only, no nodes/edges. See store.ts's syncState().
export const getSyncState = native<[], SyncState>("getSyncState");

// Same rationale as getSyncState() above, for onConnect(): the one edge
// connectEdge() just created, plus the same sync scalars — no nodes/params
// walk. null if the edge no longer exists. See store.ts's onConnect().
export const getNodePatch = native<[nodeId: number], NodePatch | false>("getNodePatch");

export const getEdgeState = native<[edgeId: number], EdgeSyncState | null>(
  "getEdgeState"
);

/** For the self-test panel and manual debugging — see ui/src/SelfTestPanel.tsx. */
export const dumpProjectXml = native<[], string>("dumpProjectXml");

/** Writes a line to loom.log, prefixed "[frontend]". Dev/debug only. */
export const logMessage = native<[string], boolean>("logMessage");

// --- Plugins (§5/§6.2, M5) ---

export const showPluginGui = native<[nodeId: number], boolean>("showPluginGui");
export const hidePluginGui = native<[nodeId: number], boolean>("hidePluginGui");

/**
 * Toggles whether a param shows as a macro knob — §6.2's "Map parameter"
 * action. Resolves the node's fresh descriptor (NodePatch), or false for an
 * unknown node.
 */
export const mapParameter = native<[nodeId: number, paramId: number, exposed: boolean], NodePatch | false>(
  "mapParameter"
);

/**
 * Enables/disables one of a plugin's declared secondary input buses (e.g. a
 * sidechain input) — see ProjectController::setPluginBusEnabled. False for
 * an unknown node, an out-of-range busIndex, bus 0 (the main bus can't be
 * toggled), or a layout the plugin itself rejected. Resolves the node's
 * fresh descriptor plus any wire the toggle dropped (NodePatch) on success.
 */
export const setPluginBusEnabled = native<
  [nodeId: number, busIndex: number, enabled: boolean],
  NodePatch | false
>("setPluginBusEnabled");

// --- Modulation system ---

/**
 * Creates (enabled=true) or removes (enabled=false) a Control input port
 * for `paramId` on `nodeId`, letting it be wired up as a modulation target
 * — §6.2's "or, if the user wants it externally modulatable, also creates a
 * Control input port" branch of "Map parameter." False for an unknown
 * node/param, a stepped param (see ParamDescriptor.stepped), or a
 * redundant enable/disable — see ProjectController::setControlTarget.
 * Resolves the node's fresh descriptor plus any wire a disable dropped
 * (NodePatch) on success.
 */
export const setControlTarget = native<
  [nodeId: number, paramId: number, enabled: boolean],
  NodePatch | false
>("setControlTarget");

/** Sets a Control edge's additive depth (undo-tracked), clamped server-side to [-1, 1]. */
export const setEdgeAmount = native<[edgeId: number, amount: number], boolean>(
  "setEdgeAmount"
);

/**
 * The live-audio-only half of setEdgeAmount — same previewParam/setParam
 * split, meant for every pointer-move tick of an amount knob's drag.
 */
export const previewEdgeAmount = native<[edgeId: number, amount: number], boolean>(
  "previewEdgeAmount"
);

/** Sets a Control edge's polarity (undo-tracked) — see EdgeDescriptor.unipolar. */
export const setEdgeUnipolar = native<[edgeId: number, unipolar: boolean], boolean>(
  "setEdgeUnipolar"
);

// --- Plugin catalogue + settings (§8, M10 polish) ---

/** The folders configured in Settings, scanned for installed plugins at startup and on every edit. */
export const getPluginFolders = native<[], string[]>("getPluginFolders");

/** Persists the folder list and kicks off a fresh background sweep — see PluginDirectoryScanner. */
export const setPluginFolders = native<[folders: string[]], boolean>("setPluginFolders");

/** Opens a native folder chooser for the Settings panel's "Add Folder..." button. Null on cancel. */
export const browsePluginFolder = native<[], string | null>("browsePluginFolder");

/** The background sweep's current in-memory catalogue — what the plugin picker lists from. */
export const getAvailablePlugins = native<[], AvailablePluginDescriptor[]>("getAvailablePlugins");

/** The canvas wire visualizer's intensity multiplier, persisted in AppSettings — see Settings.tsx. */
/** The arrangement panel's height, zoom and fullscreen, machine-level. */
export const getArrangementView = native<[], ArrangementView>("getArrangementView");
export const setArrangementView = native<[view: ArrangementView], boolean>("setArrangementView");

export const getMeterIntensity = native<[], number>("getMeterIntensity");

/** Clamped server-side to [0, 2] — see AppSettings::setMeterIntensity. */
export const setMeterIntensity = native<[value: number], boolean>("setMeterIntensity");

// --- Settings panel, Visual tab ---

export const getVisualSettings = native<[], VisualSettings>("getVisualSettings");

/** Partial update; returns the resulting full settings. pageZoom is clamped server-side. */
export const setVisualSettings = native<[settings: Partial<VisualSettings>], VisualSettings>("setVisualSettings");

// --- Settings panel, General tab ---

/** Default tempo for new projects + autosave — see AppSettings' own comments. */
export const getGeneralSettings = native<[], GeneralSettings>("getGeneralSettings");

/** Partial update; returns the resulting full settings. Values are clamped server-side. */
export const setGeneralSettings = native<[settings: Partial<GeneralSettings>], GeneralSettings>(
  "setGeneralSettings"
);

/** One snapshot for the canvas's debug-info overlay — polled only while it's on. */
export const getDebugStats = native<[], DebugStats>("getDebugStats");

/**
 * What the canvas can currently see, by node id and edge id (live/visibility.ts).
 * The backend stops sending the bulky per-node and per-edge tick readouts
 * (meter-update, filter-spectrum-update, meter-node-update, compressor gain
 * reduction, Lfo/Envelope/CurveLfo phase) for anything outside it. `null`
 * clears it back to "send everything", which is also the backend's state at
 * startup, after a page reload and after a project load.
 */
export const setLiveVisibility = native<[visibility: { nodes: number[]; edges: number[] } | null], boolean>(
  "setLiveVisibility"
);

// --- Audio output/driver settings ---

/** Driver types + (for whichever type is current) device names/sample rates/buffer sizes this machine offers. */
export const getAudioDeviceOptions = native<[], AudioDeviceOptions>("getAudioDeviceOptions");

/** The live, actually-open device setup — not just what's persisted in AppSettings. */
export const getAudioDeviceSettings = native<[], AudioDeviceSettings>("getAudioDeviceSettings");

/**
 * Applies a partial device change (switch driver type, output/input device, sample rate,
 * or buffer size) immediately, live-swapping the open device — see MainComponent::
 * applyAudioDeviceSettings. On success the resulting setup is persisted to AppSettings;
 * on failure (e.g. a device already claimed by another app) nothing is persisted and
 * `error` explains why.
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

// --- MIDI input device selection (M-MIDI.2) ---

/** Every MIDI input device this machine currently offers, plus whichever identifier is open (empty if none). */
export const getMidiDeviceOptions = native<[], MidiDeviceOptions>("getMidiDeviceOptions");

/**
 * Opens `identifier` as the MIDI input device (closing whatever was open), or closes the
 * device with no replacement if `identifier` is empty. Persists the choice to AppSettings
 * on success — see MidiBridge::applyMidiInputDevice.
 */
export const setMidiInputDevice = native<[identifier: string], { ok: boolean; error?: string }>(
  "setMidiInputDevice"
);

/**
 * Picks the hardware MIDI input device a Piano Input node (`nodeId`)
 * forwards — `identifier` is a `MidiDeviceOptions.devices[].identifier` from
 * getMidiDeviceOptions() (reused as-is for this node's dropdown), or "" for
 * None. Opens the device on that node's own live processor (independent of
 * Settings > MIDI / the global MidiControllerHub) and persists the choice
 * in the project — see ProjectController::setPianoInputDevice. `error` is
 * only meaningful when `ok` is false (unknown/wrong-kind node, or a device
 * that won't open).
 */
export const setPianoInputDevice = native<
  [nodeId: number, identifier: string],
  { ok: boolean; error?: string }
>("setPianoInputDevice");

/**
 * Picks the hardware MIDI output device a MIDI Output node sends to, from
 * `MidiDeviceOptions.outputDevices`, or "" for None. Same contract as
 * setPianoInputDevice, except the device opens in the background and the
 * call resolves once it has. `superseded`: a newer pick or the node's
 * removal came first and owns the outcome. See
 * ProjectController::setMidiOutputDevice.
 */
export const setMidiOutputDevice = native<
  [nodeId: number, identifier: string],
  { ok: boolean; error?: string; superseded?: boolean }
>("setMidiOutputDevice");

// --- MIDI Learn (M-MIDI.3 capture, M-MIDI.4 routing, M-MIDI.5 depth) ---

/** Starts listening for the next CC/note/pitch-bend message to bind to (nodeId, paramId). */
export const startMidiLearn = native<[nodeId: number, paramId: number], boolean>("startMidiLearn");

/**
 * Post-M-MIDI.11 addition: startMidiLearn's switchInput-target analogue — binds to
 * (nodeId, portId) instead, where portId is a MidiSwitch/AudioSwitch switchable input's own
 * port.id (MidiSwitchInputRow/AudioSwitchInputRow's right-click "MIDI Learn").
 */
export const startMidiLearnForSwitchInput = native<[nodeId: number, portId: number], boolean>(
  "startMidiLearnForSwitchInput"
);

/**
 * Button Macro addition: startMidiLearn's buttonMacro-target analogue — binds to
 * (nodeId, controlOutPortId), where controlOutPortId is the button's own Control Out
 * port.id (ButtonMacroNode.tsx's per-row right-click "MIDI Learn"). The resulting
 * mapping is always forced momentary server-side — see MidiMappingTargetKind's own comment.
 */
export const startMidiLearnForButtonMacro = native<[nodeId: number, portId: number], boolean>(
  "startMidiLearnForButtonMacro"
);

/** Cancels an in-progress learn with no mapping created. Always succeeds. */
export const cancelMidiLearn = native<[], boolean>("cancelMidiLearn");

/** Every MIDI mapping captured so far, persisted in the project file (M-MIDI.6). */
export const getMidiMappings = native<[], MidiMapping[]>("getMidiMappings");

/**
 * Sets a captured mapping's bipolar depth, clamped to [-1, 1] — the yellow depth sub-knob's
 * commit call (MidiMappingAmountRow, mirroring ModulationAmountRow's setEdgeAmount), undo-tracked
 * and persisted. No-op on an unknown mappingId.
 */
export const setMidiMappingAmount = native<[mappingId: number, amount: number], boolean>("setMidiMappingAmount");

/**
 * The live-audio-only half of setMidiMappingAmount (M-MIDI.6) — same previewEdgeAmount/
 * setEdgeAmount split, meant for every pointer-move tick of the depth knob's drag. Not
 * undo-tracked, not persisted.
 */
export const previewMidiMappingAmount = native<[mappingId: number, amount: number], boolean>(
  "previewMidiMappingAmount"
);

/** Sets a captured mapping's unipolar/bipolar toggle — mirrors setEdgeUnipolar. Undo-tracked. */
export const setMidiMappingUnipolar = native<[mappingId: number, unipolar: boolean], boolean>(
  "setMidiMappingUnipolar"
);

/**
 * M-MIDI.9: sets a captured mapping's takeover mode (jump/pickup/scale) — only meaningful for a
 * stepped/boolean target's mapping, see MidiTakeoverMode's own comment. A discrete commit, no
 * live-preview counterpart. Undo-tracked. No-op on an unknown mappingId.
 */
export const setMidiMappingTakeoverMode = native<[mappingId: number, mode: MidiTakeoverMode], boolean>(
  "setMidiMappingTakeoverMode"
);

/**
 * M-MIDI.9: flags/unflags a captured CC mapping as coming from a relative (endless) encoder
 * rather than an absolute knob/fader — see MidiMapping.relative's own comment for why this can
 * only ever be a manual, post-capture toggle. Undo-tracked. No-op on an unknown mappingId.
 */
export const setMidiMappingRelative = native<[mappingId: number, relative: boolean], boolean>(
  "setMidiMappingRelative"
);

/**
 * M-MIDI.10: flags/unflags a captured noteOn/noteOff mapping as a momentary/pad control — see
 * MidiMapping.momentary's own comment. Undo-tracked. No-op on an unknown mappingId.
 */
export const setMidiMappingMomentary = native<[mappingId: number, momentary: boolean], boolean>(
  "setMidiMappingMomentary"
);

/**
 * The mapping panel's (M-MIDI.7) "✕" button — erases a captured mapping outright, undo-tracked.
 * No-op on an unknown mappingId.
 */
export const removeMidiMapping = native<[mappingId: number], boolean>("removeMidiMapping");

/**
 * The mapping panel's (M-MIDI.7) "Relearn" button — starts listening for the next CC/note/
 * pitch-bend message to REBIND an existing mapping's source (device/channel/type/number),
 * keeping its id/target/depth unchanged. Same midiLearnState push (with relearnMappingId set)
 * and cancelMidiLearn cancellation path as startMidiLearn. No-op on an unknown mappingId.
 */
export const startMidiRelearn = native<[mappingId: number], boolean>("startMidiRelearn");

// --- File folders + browser/preview ---

/** The folders the Files tab and the Sampler node's picker browse on demand. */
export const getFileFolders = native<[], string[]>("getFileFolders");

/** Persists the folder list. Unlike setPluginFolders, nothing to kick off afterward — no background sweep. */
export const setFileFolders = native<[folders: string[]], boolean>("setFileFolders");

/** Opens a native folder chooser for the Settings panel's "Files" tab. Null on cancel. */
export const browseFileFolder = native<[], string | null>("browseFileFolder");

/**
 * Lists one folder's immediate contents (subfolders + usable files), fetched
 * fresh on every call — no catalogue, no background sweep. Pass `""` for
 * the browser's virtual root (the configured folders themselves).
 * `audioOnly` keeps audio files alone, for the Sampler node's picker.
 */
export const listFileFolder = native<[path: string, audioOnly: boolean], FileBrowserEntry[]>("listFileFolder");

/**
 * Recursive name search under every configured folder, run off the message
 * thread and capped at 500 entries (`truncated`). Starting a new search
 * cancels the previous one, which resolves with `cancelled` set.
 */
export const searchFiles = native<[query: string], FileSearchResult>("searchFiles");

/** The nodes of a .loomproj on disk, off the message thread. Null if unreadable. */
export const listProjectContents = native<[path: string], ProjectContentItem[] | null>("listProjectContents");

/** One new Piano Roll from a MIDI file, one undo step. 0 if the file won't parse. */
export const addPianoRollFromMidi = native<
  [path: string, x: number, y: number, parentGroupId: number],
  AddNodeResult | 0
>("addPianoRollFromMidi");

/**
 * Writes a MIDI file dropped in from outside the app (bytes only, no path)
 * to a temp file. Resolves its path, or "" if the bytes aren't a MIDI file.
 */
export const stageDroppedMidi = native<[fileName: string, base64: string], string>("stageDroppedMidi");

/**
 * Copies picked nodes of a .loomproj into this project, one undo step, top-left
 * corner at (x, y). See ProjectController::importNodesFromProject. Null if the
 * file is unreadable or nothing could be copied.
 */
export const importProjectNodes = native<
  [projectPath: string, nodeIds: number[], x: number, y: number, parentGroupId: number],
  DuplicateNodesResult | null
>("importProjectNodes");

/**
 * Plays `path` through the live audio device from `startSeconds` (default 0) — see SamplePreviewPlayer.
 * The file already in the player seeks without a new decode.
 */
export const previewSample = native<[path: string, startSeconds?: number], boolean>("previewSample");

/** Stops whatever previewSample() started, ramping to silence rather than cutting off. */
export const stopPreviewSample = native<[], boolean>("stopPreviewSample");

/**
 * The picker-driven counterpart to loadSample() below: `path` is already
 * known (the user navigated to and picked it via listFileFolder), so
 * this skips the native chooser — see FilesBridge::handleLoadSampleAtPath.
 */
export const loadSampleAtPath = native<[nodeId: number, path: string, joinNodeAdd: boolean], NodePatch | false>(
  "loadSampleAtPath"
);

/**
 * Fills in a node the "Plugin" palette entry already added empty —
 * `pluginId` is an AvailablePluginDescriptor.id from getAvailablePlugins().
 * Same PluginLoadResult contract the old file-chooser-driven loadPlugin()
 * used to have. Unlike restartPlugin, the native side now runs its bounded
 * blocking scan on a background thread rather than the message thread, so
 * this Promise can take a couple of seconds to resolve without freezing the
 * rest of the UI meanwhile — see ProjectController::finishInstantiatePlugin
 * and PluginInstantiationWorker. `joinNodeAdd`, for a node the same drop just
 * created, keeps the load in the node's addNode undo step if it is still the
 * latest.
 */
export const instantiatePlugin = native<
  [nodeId: number, pluginId: string, sandboxed: boolean, joinNodeAdd: boolean],
  PluginLoadResult
>("instantiatePlugin");

/** Stars/unstars a plugin (by its catalogue id) — favorited plugins sort first from getAvailablePlugins(). */
export const setPluginFavorite = native<[pluginId: string, favorite: boolean], boolean>(
  "setPluginFavorite"
);

// --- Out-of-process plugin sandboxing (§5.3/§8, M9) ---

/** Debug/demo affordance (§8 M9's "a debug 'simulate crash' command"): kills the sandboxed node's child process. */
export const simulatePluginCrash = native<[nodeId: number], boolean>("simulatePluginCrash");

/**
 * Reloads a crashed sandboxed node with its prior parameter state — see
 * ProjectController::restartPlugin. Resolves the node's fresh descriptor
 * (NodePatch, `crashed` cleared), or false.
 */
export const restartPlugin = native<[nodeId: number], NodePatch | false>("restartPlugin");

// --- Persistence (§7, M8) ---

/**
 * Writes the current project (`*.loomproj`). Plain save goes straight to the
 * current project file and only opens a native "save" chooser for a project
 * that has none yet; `saveAs` always opens it. The path never crosses the
 * bridge, only whether it succeeded. False on a cancelled chooser or a write
 * failure (see ProjectBridge::handleSaveProject).
 */
export const saveProject = native<[saveAs?: boolean], boolean>("saveProject");

/**
 * Opens a native "open" file chooser and replaces the current project with
 * whatever it loads. False on a cancelled chooser or a file that doesn't
 * parse as a valid project (see ProjectBridge::handleLoadProject) — the
 * previous project is left untouched in that case, matching
 * ProjectController::loadProjectFromFile's contract.
 */
export const loadProject = native<[], boolean>("loadProject");

/**
 * Discards the current in-memory project and replaces it with a fresh
 * blank-slate one (empty tree, a default Output + Mixer pre-wired together,
 * tempo reset to Settings' configured default) — no file chooser, no disk
 * write of any kind, matching ProjectController::newProject's contract.
 * Always resolves true; a caller that wants to keep unsaved work should
 * call saveProject() first, same as the risk any other destructive action
 * here already carries.
 */
export const newProject = native<[], boolean>("newProject");

/**
 * File > Examples: the example projects compiled into Loom.exe, by name
 * (no .loomproj), sorted. See ProjectBridge::handleListExamples.
 */
export const listExamples = native<[], string[]>("listExamples");

/**
 * Loads one example as an untitled project, so Save asks where to write.
 * Discards the current project without asking: the caller confirms first.
 * False for an unknown name or while an export or freeze render runs.
 */
export const openExample = native<[name: string], boolean>("openExample");

/** Help > About: version, copyright, source repository, and whether the
 *  third-party notices file sits next to Loom.exe. See WindowBridge. */
export const getAppInfo = native<[], AppInfo>("getAppInfo");

/**
 * Opens one of a fixed set of links: the source repository, its releases
 * page, the AGPL text, or THIRD_PARTY_NOTICES.txt next to Loom.exe. The
 * page never passes a URL itself. False when that target is unavailable.
 */
export const openAppLink = native<[target: AppLinkTarget], boolean>("openAppLink");

/**
 * Answers a project-open-request push (a double-clicked .loomproj while the
 * current project is dirty). true loads the parked file, false drops it. The
 * path itself stays native-side. Resolves whether a load happened and
 * succeeded; the refresh is driven by the project-opened push either way.
 */
export const resolvePendingProjectOpen = native<[accepted: boolean], boolean>("resolvePendingProjectOpen");

// --- M10 ---

/** Replaces a PianoRoll node's full pattern — see ProjectController::setPianoRollNotes. */
export const setPianoRollNotes = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  boolean
>("setPianoRollNotes");

/** Piano Roll v2: replaces the CC, pitch-bend and mod lanes. A mod lane changes the ports, so this returns the node's patch. */
export const setPianoRollLanes = native<[nodeId: number, lanes: PianoRollLane[]], NodePatch | false>("setPianoRollLanes");

/** Piano Roll v2 audition: a note on or off out of the node's MIDI out now. Velocity 0..1. */
export const previewPianoRollNote = native<[nodeId: number, pitch: number, velocity: number, on: boolean], boolean>(
  "previewPianoRollNote"
);

/** Releases every audition note the node is holding. */
export const releasePianoRollPreviews = native<[nodeId: number], boolean>("releasePianoRollPreviews");

/** Step input: note-ons that reached the node's MIDI In since the last call, and keys still held. */
export const takePianoRollInputNotes = native<
  [nodeId: number],
  { notes: { pitch: number; velocity: number }[]; held: number }
>("takePianoRollInputNotes");

/**
 * Opens a native file dialog and imports the chosen Standard MIDI File into
 * a PianoRoll node, replacing its pattern — see
 * ProjectController::importPianoRollMidi. Resolves false if the dialog was
 * cancelled or the file couldn't be read, else the node's fresh descriptor
 * (NodePatch) carrying the new notes (same "backend owns the file dialog"
 * shape as loadSample below, not an optimistic store patch). A `path`
 * skips the dialog and imports that file directly.
 */
export const importPianoRollMidi = native<[nodeId: number, path?: string], NodePatch | false>(
  "importPianoRollMidi"
);

/**
 * Opens a native file dialog and exports a PianoRoll node's current pattern
 * as a Standard MIDI File — see ProjectController::exportPianoRollMidi.
 * Resolves false if the dialog was cancelled or the file couldn't be
 * written.
 */
export const exportPianoRollMidi = native<[nodeId: number], boolean>("exportPianoRollMidi");

/**
 * Replaces a Sequencer node's full step pattern — see
 * ProjectController::setSequencerSteps. Same shape as setPianoRollNotes
 * above (a MidiNoteDescriptor per active step); a note's pitch is C3 + the
 * step's own semitone offset, clamped by the backend to +/-36.
 */
export const setSequencerSteps = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  boolean
>("setSequencerSteps");

/**
 * Changes a Sequencer node's Rate (grid subdivision) — see
 * ProjectController::setSequencerRate. `rateIndex` is a stepped index into
 * NOTE_DIVISIONS_BEATS (lib/length/lengthUnits.ts). The backend rescales the
 * node's own current pattern to match (read fresh from its own descriptor,
 * not sent here) as a single undo step — see that method's own comment.
 */
export const setSequencerRate = native<[nodeId: number, rateIndex: number], boolean>("setSequencerRate");

/**
 * Replaces a Drum Pattern node's hits, see ProjectController::
 * setDrumPatternSteps. One MidiNoteDescriptor per hit: pitch 36..51 (the
 * lane), startBeat on the step grid, lengthBeats one step. Resolves false
 * when the backend refuses the pattern (off-grid, duplicate, bad pitch).
 */
export const setDrumPatternSteps = native<
  [nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number],
  boolean
>("setDrumPatternSteps");

/** Changes a Drum Pattern node's Rate, rescaling its hits, see ProjectController::setDrumPatternRate. */
export const setDrumPatternRate = native<[nodeId: number, rateIndex: number], boolean>("setDrumPatternRate");

/** Loads one file onto a Drum Kit pad, see ProjectController::loadDrumPadSample. */
export const loadDrumPadSample = native<[nodeId: number, pad: number, path: string], NodePatch | false>(
  "loadDrumPadSample"
);

/**
 * Loads several files from `pad` upward: the first lands on `pad`, the rest
 * fill the next empty pads, no wrap. `skipped` counts the files that found
 * no pad or could not be read. See ProjectController::loadDrumPadSamples.
 */
export const loadDrumPadSamples = native<
  [nodeId: number, pad: number, paths: string[]],
  (NodePatch & { skipped: number }) | false
>("loadDrumPadSamples");

/** Opens the native file chooser for a pad. Several picked files fill upward, like loadDrumPadSamples. */
export const chooseDrumPadSample = native<[nodeId: number, pad: number], (NodePatch & { skipped: number }) | false>(
  "chooseDrumPadSample"
);

/** Clears a pad's file and name, keeping its params. Removes its port when on Port. */
export const clearDrumPad = native<[nodeId: number, pad: number], NodePatch | false>("clearDrumPad");

/** Renames a pad, its 13 params and its port in one undo step. "" restores the file name. */
export const renameDrumPad = native<[nodeId: number, pad: number, name: string], NodePatch | false>("renameDrumPad");

/** Plays a pad's sample reversed, swapping the live buffer. */
export const setDrumPadReverse = native<[nodeId: number, pad: number, on: boolean], NodePatch | false>(
  "setDrumPadReverse"
);

/** Sends a pad to its own port (true) or back to the main mix (false), adding or removing the port. */
export const setDrumPadOutput = native<[nodeId: number, pad: number, port: boolean], NodePatch | false>(
  "setDrumPadOutput"
);

/** Plays a pad through the real node, transport stopped or not. No undo step. velocity is 0..1. */
export const auditionDrumPad = native<[nodeId: number, pad: number, velocity: number, on: boolean], boolean>(
  "auditionDrumPad"
);

/**
 * Replaces a MidiSwitch node's Rotation steps and Random weights (plus the
 * mode/grid values, kept here as one gesture rather than split against the
 * generic setParam call) — see ProjectController::setMidiSwitchState.
 * `mode` is 0 = Manual, 1 = Rotation, 2 = Random. `gridNumerator`/
 * `gridDenominator` express the grid directly as a fraction of a beat (e.g.
 * 1/4 = a quarter-beat, 4/1 = one bar at 4/4) — see
 * MidiSwitchOutputProcessor::setSwitchState's own comment.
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

/**
 * Replaces a CurveLfo node's full drawn waveform — see
 * ProjectController::setCurveLfoPoints. The backend sorts `points` ascending
 * by x and clamps x/y/curve into their declared ranges regardless of what's
 * sent here; a call with an empty array is a silent no-op (a curve can never
 * have zero points to evaluate).
 */
export const setCurveLfoPoints = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setCurveLfoPoints");

/**
 * Replaces an Oscillator node's "Custom" waveform — the single-cycle shape
 * drawn in the curve editor. See ProjectController::setOscillatorWaveform;
 * same sort/clamp/empty-is-a-no-op contract as setCurveLfoPoints above. The
 * backend pre-renders the points to a wavetable, so only Waveform = Custom
 * actually hears the change.
 */
export const setOscillatorWaveform = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setOscillatorWaveform");

/**
 * Replaces a Saturation node's Custom transfer curve. See
 * ProjectController::setSaturationCurve: 2 to 256 points, sorted by x, first
 * pinned to x 0 and last to x 1, y and curve clamped. False when refused.
 * One undo step per call.
 */
export const setSaturationCurve = native<[nodeId: number, points: CurveLfoPoint[]], boolean>("setSaturationCurve");

/**
 * Mode A's own shape at its current Shape A: `count` evenly spaced outputs
 * for shaper input -1..+1, unit drive, no bias. Backs the curve editor's
 * "Copy Mode A". Empty for a node with no live processor.
 */
export const getSaturationModeACurve = native<[nodeId: number, count: number], number[]>("getSaturationModeACurve");

/**
 * Queues a one-off manual switch to `inputPort`, landing on the next grid
 * boundary regardless of the node's current Rotation/Random automation —
 * see ProjectController::queueMidiSwitchInput. Live-audio-only, no undo
 * transaction (mirrors previewParam, not setParam).
 */
export const queueMidiSwitchInput = native<[nodeId: number, inputPort: number], boolean>(
  "queueMidiSwitchInput",
);

/**
 * Adds one Midi-In input, as one undo step. False for an unknown/non-
 * MidiSwitch node or one already at the 8-input cap — see GraphModel::
 * addMidiSwitchInput.
 */
export const addMidiSwitchInput = native<[nodeId: number], NodePatch | false>("addMidiSwitchInput");

/**
 * Removes Midi-In input `portId`, dropping any edge wired into it and any
 * Rotation step/Random weight entry that referenced it, as one undo step.
 * False for an unknown node/port id or a node already at the 2-input floor
 * (a switcher always keeps at least two) — see GraphModel::
 * removeMidiSwitchInput. NOTE: this can rename the DISPLAY names of the
 * surviving inputs ("MIDI In 1".."MIDI In N", renumbered gapless) — their
 * ids are untouched. Returns the node's fresh descriptor (NodePatch) so the
 * store patches that one node instead of refetching the graph.
 */
export const removeMidiSwitchInput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeMidiSwitchInput",
);

/**
 * setMidiSwitchState's exact analogue for an AudioSwitch node — see
 * ProjectController::setAudioSwitchState. Reuses MidiSwitchRotationStep/
 * MidiSwitchInputWeight (same shape, same wire keys — see types.ts's own
 * NodeDescriptor.rotation/weights comment for why one generic pair of types
 * covers both kinds).
 */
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

/**
 * queueMidiSwitchInput's exact analogue for an AudioSwitch node — see
 * ProjectController::queueAudioSwitchInput. Same live-audio-only, no undo
 * transaction contract.
 */
export const queueAudioSwitchInput = native<[nodeId: number, inputPort: number], boolean>(
  "queueAudioSwitchInput",
);

/**
 * addMidiSwitchInput's exact analogue for an AudioSwitch node — see
 * GraphModel::addAudioSwitchInput for what's refused (an unknown/non-
 * AudioSwitch node, or one already at the 8-input cap).
 */
export const addAudioSwitchInput = native<[nodeId: number], NodePatch | false>("addAudioSwitchInput");

/**
 * removeMidiSwitchInput's exact analogue for an AudioSwitch node — see
 * GraphModel::removeAudioSwitchInput. Same "can rename survivors' DISPLAY
 * names, ids stay put" contract, same NodePatch result.
 */
export const removeAudioSwitchInput = native<[nodeId: number, portId: number], NodePatch | false>(
  "removeAudioSwitchInput",
);

/**
 * Renames one switchable input of a MIDI/Audio Clips node (MidiSwitch/
 * AudioSwitch) — see ProjectController::renameSwitchInput. An empty name
 * restores the default "MIDI In N"/"Audio In N". Undoable. Returns a
 * NodePatch, false when refused.
 */
export const renameSwitchInput = native<[nodeId: number, portId: number, name: string], NodePatch | false>(
  "renameSwitchInput",
);

/** Sets the project-wide tempo (BPM), clamped server-side to [20, 300]. */
export const setTempo = native<[bpm: number], boolean>("setTempo");

// --- Transport play/stop ---

/** Starts the transport — see TransportState.h. Resumes from wherever it was left (position 0, unless already playing). */
export const play = native<[], boolean>("play");

/**
 * Stops the transport and resets its position to the top (a two-button transport, not play/pause) — see TransportState.h.
 * Resolves `changed` when a take landed, plus a NodePatch over every node stopping edited (null if none).
 */
export const stop = native<[], StopResult>("stop");

/** Ctrl+Space while playing: stop() that parks the play head where it stopped instead of at bar 1. */
export const pause = native<[], StopResult>("pause");

/** Ctrl+Space while stopped: plays from where the last Stop or pause left the song, unless a seek came since. */
export const resume = native<[], boolean>("resume");

/** The toolbar's click track (Metronome.h). Never rendered into an export. Per machine, persisted in AppSettings. */
export const getMetronomeEnabled = native<[], boolean>("getMetronomeEnabled");

/** Turns the click on or off. Resolves the live state afterwards. */
export const setMetronomeEnabled = native<[enabled: boolean], boolean>("setMetronomeEnabled");

// --- Song export (SongExporter.h) ---

export interface SongExportOptions {
  format: "wav" | "flac";
  bitDepth: 16 | 24 | 32;   // 32 = float, WAV only
  sampleRate: number;       // 0 = the audio device's rate
  startBeats: number;
  endBeats: number;
  tailSeconds: number;      // rendered after the range with the transport stopped
  normalize: boolean;       // peak normalize to -0.3 dBFS
  dither: boolean;          // TPDF, 16-bit only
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
 * Opens a save dialog, then renders the song offline with the audio device
 * detached. Resolves once the file is written, cancelled or failed. Play,
 * Stop, seek and tempo are refused while it runs. Progress arrives on
 * onSongExportProgress meanwhile. See ProjectBridge::handleExportSong.
 */
export const exportSong = native<[options: SongExportOptions], SongExportResult>("exportSong");

/** Stops a running export. The pending exportSong call then resolves with cancelled true. */
export const cancelSongExport = native<[], boolean>("cancelSongExport");

export interface SongExportProgressEvent {
  active: boolean;
  progress: number;         // 0..1 across render and encode
  phase: "render" | "encode";
}

// --- Subgraph freeze (ProjectController::planFreeze, FreezeRenderer.h) ---

export interface FreezeResult {
  ok: boolean;
  cancelled: boolean;
  error: string;
}

/**
 * Renders `nodeId` plus everything upstream that feeds only it into a loop
 * of `bars` bars starting at `startBar` (from 1), then swaps the set for the
 * loop and locks it. The audio device is detached while it renders, like a
 * song export. Resolves once applied, cancelled or failed; the caller then
 * resyncs. Progress arrives on onFreezeProgress. See ProjectBridge::handleFreezeNode.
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
// The window has no OS title bar at all — App.tsx's Toolbar is the only
// one, so it needs these to do what a native title bar would otherwise get
// for free. See WindowBridge.h's class comment.

/** Minimises the window to the taskbar. */
export const minimizeWindow = native<[], boolean>("minimizeWindow");

/** Toggles maximised/restored and returns the new state. */
export const toggleMaximizeWindow = native<[], boolean>("toggleMaximizeWindow");

/** Bootstrap query for the initial minimise/restore icon on mount — the window starts already maximised. */
export const isWindowMaximized = native<[], boolean>("isWindowMaximized");

/** The first graph fetch finished: closes the native splash. */
export const frontendReady = native<[], boolean>("frontendReady");

/** Requests app quit the same way the OS's own close button would (Alt+F4/taskbar still work independently of this). */
export const closeWindow = native<[], boolean>("closeWindow");

/**
 * Starts a native window-move drag, as if the user had pressed down on a
 * real OS title bar's caption — call on mousedown in the header's drag
 * region (not on any of its buttons). Windows-only; a no-op elsewhere.
 */
export const startWindowDrag = native<[], boolean>("startWindowDrag");

/**
 * Warps the cursor to the opposite vertical edge of its monitor when it sits
 * within a few pixels of the top or bottom. True when it warped. Used by
 * lib/drag/wrapDrag.ts so value drags never stall at the screen border.
 */
export const wrapCursorVertically = native<[], boolean>("wrapCursorVertically");

// --- M10 polish: Sampler ---

/**
 * Opens a native "open" file chooser (WAV/AIFF/FLAC/Ogg/MP3) for `nodeId`
 * and loads whatever's picked into its live SamplerProcessor — the file
 * path never crosses the bridge, only whether it succeeded. False on a
 * cancelled chooser, a file no registered format can read, or `nodeId`
 * not being a Sampler node — see ProjectController::loadSample. On success
 * resolves the node's fresh descriptor (NodePatch).
 */
export const loadSample = native<[nodeId: number], NodePatch | false>("loadSample");

/**
 * Zoom-aware windowed waveform peaks — downsampled min/max peaks (one entry
 * per bucket) for the span `[startSeconds, endSeconds]` of the file at
 * `path`, plus its whole-file `durationSeconds` and the actual (file-bounds-
 * clamped) window the buckets cover (`windowStartSeconds`/
 * `windowEndSeconds`) — see ProjectController::getSampleWaveformWindow for
 * the full contract. `endSeconds <= 0` means "to the end of the file."
 * `buckets` is clamped natively to [16, 4096]. Re-decodes fresh from disk on
 * every call unless `path` is already resolved in the backend's own
 * AudioLoop sample cache (never inserted into it by this call either way),
 * so call this again whenever the requested window/bucket count actually
 * changes rather than once at mount. `ok` is false for an empty path or a
 * file that no longer decodes.
 *
 * Keyed by an explicit path rather than a node id — SamplerNode.tsx's own
 * visualizer calls this with its Sampler node's samplePath, buckets == 256
 * and no window (startSeconds/endSeconds both 0) to stay pixel-identical to
 * the old fixed-256-bucket getSampleWaveform() this replaced; AudioLoop's
 * per-track/per-clip waveforms (AudioLoopNode.tsx/AudioLoopEditor.tsx, see
 * audioLoopShared.ts) need one fetch per unique (path, window, bucket count)
 * combination, not one per node, since a clip references an arbitrary file
 * and the same file commonly repeats across clips/tracks/nodes.
 */
export const getSampleWaveformWindow = native<
  [path: string, startSeconds: number, endSeconds: number, buckets: number],
  SampleWaveformWindow
>("getSampleWaveformWindow");

/**
 * Stars/unstars a sample file or sample folder (by full path) — starred
 * paths appear inside the picker's virtual "Favorites" folder (a
 * FileBrowserEntry with `path` set to that folder's own sentinel, listed
 * via listFileFolder() exactly like any real folder) — see
 * FilesBridge::handleListFileFolder.
 */
/**
 * Buckets published after `sinceCount` for `nodeId`'s in-progress Recorder
 * take — see ProjectController::getRecorderWaveform. Pull-based (NOT part
 * of the 30Hz recorder-state-update push) precisely so the bulk peak data
 * doesn't ride a fixed-rate channel — see store.ts's syncRecorderWaveform,
 * which calls this only when recorder-state-update signals there's
 * something new. Pass 0 for `sinceCount` to fetch everything so far.
 */
export const getRecorderWaveform = native<[nodeId: number, sinceCount: number], RecorderWaveformDelta>(
  "getRecorderWaveform",
);

/**
 * Every take `nodeId` has recorded this session, oldest-first — see
 * ProjectController::getRecorderTakeHistory. In-memory/session-only (does
 * not survive an app restart/project reload); changes only on a successful
 * stop/finalize, so RecorderNode.tsx refetches on mount and whenever
 * `recording` transitions true -> false, not on a fixed timer.
 */
export const getRecorderTakeHistory = native<[nodeId: number], RecorderTake[]>("getRecorderTakeHistory");

/**
 * Opens a native "save" dialog pre-filled with the take's own file name,
 * then copies that take's file to wherever the user picks — see
 * ProjectController::exportRecorderTake. `takeIndex` is into
 * getRecorderTakeHistory()'s own oldest-first ordering, not a display
 * position (RecorderNode.tsx renders the list newest-first — see its own
 * comment for why the index passed here must stay the original one).
 * Resolves false if the user cancels the dialog or the copy fails.
 */
export const exportRecorderTake = native<[nodeId: number, takeIndex: number], boolean>("exportRecorderTake");

/**
 * getRecorderTakeHistory's counterpart for a MidiRecorder node — see
 * ProjectController::getMidiRecorderTakeHistory. Same "in-memory/
 * session-only, refetch on mount or on recording true -> false" contract.
 */
export const getMidiRecorderTakeHistory = native<[nodeId: number], MidiRecorderTake[]>(
  "getMidiRecorderTakeHistory",
);

/**
 * Turns take `takeIndex` into a new Piano Roll node beside the recorder, one
 * undo step — see ProjectController::createPianoRollFromMidiRecorderTake.
 * `takeIndex` is into getMidiRecorderTakeHistory()'s own oldest-first
 * ordering. Resolves the same graph delta addPianoRollFromMidi does, or 0.
 */
export const createPianoRollFromMidiRecorderTake = native<[nodeId: number, takeIndex: number], AddNodeResult | 0>(
  "createPianoRollFromMidiRecorderTake",
);

/**
 * Opens a native "save" dialog pre-filled with "Take N.mid", then writes
 * that take as a Standard MIDI File wherever the user picks — see
 * ProjectController::exportMidiRecorderTake. Same shape/contract as
 * exportRecorderTake just above.
 */
export const exportMidiRecorderTake = native<[nodeId: number, takeIndex: number], boolean>(
  "exportMidiRecorderTake",
);

/**
 * Buckets published after `sinceCount` for `nodeId`'s in-progress Resampler
 * capture — see ProjectController::getResamplerWaveform. Same pull-based
 * contract as getRecorderWaveform above.
 */
export const getResamplerWaveform = native<[nodeId: number, sinceCount: number], ResamplerWaveformDelta>(
  "getResamplerWaveform",
);

/**
 * Selects section `index` (into `resamplerSections`) as the currently
 * playable one — decodes it, publishes it to the live playback voice, and
 * persists the selection. See ProjectController::setResamplerSection.
 * Resolves the node's fresh descriptor (NodePatch) carrying the new
 * resamplerSelectedSection, or false.
 */
export const setResamplerSection = native<[nodeId: number, index: number], NodePatch | false>("setResamplerSection");

/**
 * A STORED section's decoded peaks — what the node draws once a capture is
 * finished and the live in-progress waveform (getResamplerWaveform above) no
 * longer describes what is actually loaded for playback. Resolved natively by
 * (nodeId, index) into the node's own section list, never by a raw path from
 * here — the same rule exportResamplerSection follows, and the reason
 * ResamplerSection carries no samplePath. Shares getSampleWaveformWindow's
 * own return shape. See ProjectController::getResamplerSectionWaveform.
 */
export const getResamplerSectionWaveform = native<
  [nodeId: number, index: number, buckets: number],
  SampleWaveformWindow
>("getResamplerSectionWaveform");

/**
 * The longest upstream audio-path latency reaching this node's Audio In, in
 * milliseconds — what the node's "Auto" button next to Start Offset seeds
 * from. Positive: a latent chain's audio arrives that far after the bar line
 * the capture started on, so the playback start point moves later by the same
 * amount. Already clamped to Start Offset's own range. See
 * ProjectController::getResamplerAutoStartOffsetMs.
 */
export const getResamplerAutoStartOffset = native<[nodeId: number], number>("getResamplerAutoStartOffset");

/**
 * Removes section `index`'s descriptor entry — its WAV file is deliberately
 * left on disk (undo needs it to still exist) — see
 * ProjectController::deleteResamplerSection. Resolves the node's fresh
 * descriptor (NodePatch), or false.
 */
export const deleteResamplerSection = native<[nodeId: number, index: number], NodePatch | false>("deleteResamplerSection");

/** Renames section `index` — see ProjectController::renameResamplerSection. */
export const renameResamplerSection = native<[nodeId: number, index: number, name: string], boolean>(
  "renameResamplerSection",
);

/**
 * Fires (on=true) or releases (on=false) the live playback voice directly —
 * bypasses the param/undo system entirely, so auditioning never costs an
 * undo step or replays on project load. See
 * ProjectController::triggerResamplerPlayback.
 */
export const triggerResamplerPlayback = native<[nodeId: number, on: boolean], void>("triggerResamplerPlayback");

/**
 * "Convert to Sampler" (replace=true) / "Copy to Sampler" (replace=false) —
 * see ProjectController::convertResamplerToSampler. Returns the same
 * delta-plus-newNodeId shape as addNode, or a bare 0 on failure (no section
 * selected, or its file is missing/unreadable).
 */
export const convertResamplerToSampler = native<[nodeId: number, replace: boolean], AddNodeResult | 0>(
  "convertResamplerToSampler",
);

/**
 * Opens a native "save" dialog pre-filled with the section's own file name,
 * then copies that section's file to wherever the user picks — see
 * ProjectController::exportResamplerSection. Same shape/contract as
 * exportRecorderTake above.
 */
export const exportResamplerSection = native<[nodeId: number, index: number], boolean>("exportResamplerSection");

export const setFileFavorite = native<[path: string, favorite: boolean], boolean>(
  "setFileFavorite"
);

// --- Node presets (a global, per-machine library — see
// Source/App/PresetListing.h and ProjectController::saveNodeAsPreset) ---

/**
 * Snapshots a node's full current state (every param value, plus — for a
 * plugin node — its internal state blob) to a new preset file, named after
 * the node's own current (user-editable) name — falling back to the
 * "Preset"/"Preset 2"/... sequence only when the node was never renamed —
 * since there's no blocking name-prompt dialog anywhere in this app — see
 * ContextMenu.tsx's "Save as Preset" and ProjectController::saveNodeAsPreset.
 * `error` is only meaningful when `ok` is false.
 */
export const savePreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("savePreset");

/**
 * Right-click "Make Default Preset" — saves the node's current state as the
 * fixed-name "default" preset for its kind (or, for a plugin node, that
 * exact plugin), overwriting any previous one rather than minting a
 * "default 2". Every later freshly created node of that kind is then
 * materialized from it — see ContextMenu.tsx's "Make Default Preset" and
 * ProjectController::saveNodeAsPreset's forcedName path. Same
 * {ok,name,path,error} shape as savePreset above.
 */
export const makeDefaultPreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("makeDefaultPreset");

/**
 * Lists one group's saved presets — either a built-in NodeKind (`groupKey`
 * is the kind string, `isPlugin` false) or a specific plugin's own
 * catalogue id (`isPlugin` true) — never the generic "plugin" kind, since
 * different plugins have entirely different parameter sets.
 */
export const listPresets = native<[groupKey: string, isPlugin: boolean], PresetEntry[]>("listPresets");

/** Rewrites only the preset's display name — its `path` never changes, see PresetEntry's own comment. */
export const renamePreset = native<[path: string, newName: string], boolean>("renamePreset");

/** Plain file delete. */
export const deletePreset = native<[path: string], boolean>("deletePreset");

/**
 * One saved curve in the user's curve library, see Source/App/
 * PresetListing.h's "Curve presets". Separate from node presets: loading
 * one replaces only a curve's points. `points` arrive sanitized: sorted,
 * clamped, first at x 0, at least two.
 */
export interface CurvePresetEntry {
  name: string;
  path: string;
  points: CurveLfoPoint[];
}

/** Every curve preset, sorted by name, points included. */
export const listCurvePresets = native<[], CurvePresetEntry[]>("listCurvePresets");

/**
 * Saves `points` under `name`, overwriting a preset of the same name
 * (case-insensitive). `ok` is false for an empty name, fewer than two
 * points or a failed write.
 */
export const saveCurvePreset = native<
  [name: string, points: CurveLfoPoint[]],
  { ok: boolean; name: string; path: string }
>("saveCurvePreset");

/** Deletes one curve preset. Refuses any path outside the curve folder. */
export const deleteCurvePreset = native<[path: string], boolean>("deleteCurvePreset");

/**
 * Atomic: creates a node from `presetPath`'s saved snapshot and applies its
 * captured state as ONE undo step — see ProjectController::
 * createNodeFromPreset. No `kind`/`pluginId` argument: the preset file
 * already carries its own kind/pluginIdentifier. Returns the same
 * delta-plus-newNodeId shape as addNode, or a bare 0 if the file is
 * missing/corrupt or (for a plugin preset) the plugin can no longer be
 * loaded.
 */
export const addNodeFromPreset = native<
  [presetPath: string, x: number, y: number, parentGroupId: number],
  AddNodeResult | 0
>("addNodeFromPreset");

// --- Group presets (Source/App/PresetListing.h's Group bucket — a
// separate "LoomGroupPreset" root tag from the single-node format above,
// see ProjectController::saveGroupAsPreset's own class doc comment) ---

/**
 * Right-click "Save Group as Preset" on a Group node — snapshots the
 * group's ENTIRE contents (every member at any nesting depth, every
 * internal edge, every exposed-parameter mirror, nested sub-groups) to a
 * new preset file — see ProjectController::saveGroupAsPreset. Same
 * {ok, name, path, error} shape as savePreset() above.
 */
export const saveGroupPreset = native<
  [nodeId: number],
  { ok: boolean; name: string; path: string; error: string }
>("saveGroupPreset");

/**
 * Atomic: restores a captured group as a brand-new Group elsewhere, as ONE
 * undo step — see ProjectController::createGroupFromPreset. Same
 * GraphDelta-plus-groupId shape createGroup() returns just above,
 * generalized to however many nodes/edges the captured group actually had.
 * null if the preset file is missing/corrupt.
 */
export const addGroupFromPreset = native<
  [presetPath: string, x: number, y: number, parentGroupId: number],
  CreateGroupResult | null
>("addGroupFromPreset");

// --- Overview panel ---

/**
 * Adds (true) or removes (false) nodeId's reference in the Overview canvas
 * — any node kind, no filter — see NodeDescriptor.inOverview and
 * ProjectController::setNodeInOverview. Removing clears overviewX/overviewY
 * server-side too (the "absent means default" convention setNodeParentGroup
 * already follows for parentGroupId), so re-adding the same node later
 * lands it back at {0,0} rather than its old spot. False for an unknown
 * node id.
 */
/**
 * Parallel graph render: a plugin node's "Audio thread only" flag, for a
 * plugin that misbehaves when processed from a worker thread. One undo step.
 */
export const setNodeAudioThreadOnly = native<[nodeId: number, audioThreadOnly: boolean], boolean>(
  "setNodeAudioThreadOnly"
);

export const setNodeInOverview = native<[nodeId: number, inOverview: boolean], boolean>(
  "setNodeInOverview"
);

// --- Arrangement panel (see ProjectController's arrangement section) ---

/** The full, normalized arrangement. */
export const getArrangement = native<[], ArrangementResult>("getArrangement");

/**
 * Wholesale replace, one undo step, normalized and republished. Every
 * committed panel edit uses this; a drag previews locally and calls it once
 * on release. `ok` false means the edit was refused (a lane would flatten
 * past ARRANGEMENT_LIMITS.maxFlatSegments) and nothing changed.
 */
export const setArrangement = native<[state: Arrangement], ArrangementResult>("setArrangement");

/**
 * setArrangement plus whole track lists for any number of Audio Loops, as
 * one undo step: a group edit in the panel can span both. Refused as a
 * whole, like setArrangement. See ProjectController::setArrangementAndAudioLoops.
 */
export const setArrangementAndAudioLoops = native<
  [state: Arrangement, edits: { nodeId: number; tracks: AudioLoopTrackDescriptor[]; loopLengthBeats: number }[]],
  ArrangementResult
>("setArrangementAndAudioLoops");

/** Requests a transport seek, in beats. Playing or stopped; no undo. */
export const seekTransport = native<[ppq: number], boolean>("seekTransport");

/** Reattaches one detached lane (the lane's Resume button). No undo. */
export const resumeArrangementLane = native<[nodeId: number], boolean>("resumeArrangementLane");

/** Adds or removes a switch node's lane, one undo step. */
/**
 * Adds or removes a knob's automation lane. A Group's mirrored knob
 * resolves to the param it mirrors. ok false: stepped, unknown, or limits.
 */
export const setParamInArrangement = native<[nodeId: number, paramId: number, inArrangement: boolean], ArrangementResult>(
  "setParamInArrangement"
);

/** Reattaches one automation lane a live knob move detached. */
export const resumeAutomationLane = native<[nodeId: number, paramId: number], boolean>("resumeAutomationLane");

/**
 * Automation record: arms or disarms the top bar's Record. Disarming during
 * a run punches out and commits. Arming leaves Live, hence `live`.
 */
export const setArrangementRecord = native<[armed: boolean], { armed: boolean; live: boolean }>("setArrangementRecord");

/**
 * The Arrangement panel's Live switch: true plays the graph as if the
 * arrangement were empty, false plays the arrangement again with every lane
 * reattached. Saved with the project, no undo. Going Live disarms Record.
 */
export const setArrangementLive = native<[live: boolean], { live: boolean; armed: boolean }>("setArrangementLive");

export const setNodeInArrangement = native<[nodeId: number, inArrangement: boolean], ArrangementResult>(
  "setNodeInArrangement"
);

/**
 * Commits nodeId's own position WITHIN the Overview canvas — independent of
 * its ordinary canvas position (moveNode/x/y above), so rearranging the
 * graph never disturbs a performance layout and vice versa. Meaningless
 * while inOverview is false; see NodeDescriptor.overviewX/overviewY and
 * ProjectController::setOverviewNodePosition. False for an unknown node id.
 */
export const setOverviewNodePosition = native<[nodeId: number, x: number, y: number], boolean>(
  "setOverviewNodePosition"
);

/** moveNodes' Overview counterpart: one undo step per gesture. */
export const setOverviewNodePositions = native<[moves: NodeMove[]], boolean>("setOverviewNodePositions");

/**
 * Note node: replaces the whole text body, as one undo step. Committed
 * once on blur/Escape/Ctrl+Enter (NoteNode.tsx), never per keystroke; see
 * the design spec's "Undo granularity" section. False for an unknown node
 * id or a node whose kind isn't "note".
 */
export const setNoteText = native<[nodeId: number, text: string], boolean>("setNoteText");
// Tunnel In/Out - see ProjectController::setTunnelChannel/renameTunnelChannel/
// setTunnelKind. Each returns false when refused (cycle, name in use, ...).
export const setTunnelChannel = native<[nodeId: number, channel: string], boolean>("setTunnelChannel");
export const renameTunnelChannel = native<[nodeId: number, name: string], boolean>("renameTunnelChannel");
export const setTunnelKind = native<[nodeId: number, kind: PortKind], boolean>("setTunnelKind");

/**
 * Note node: sets font size and color together, as one undo step (not
 * two, despite writing two properties). fontSize is clamped server-side to
 * [8, 48]; color is an opaque KEY (NoteNode.tsx's NOTE_COLOR_TOKENS), never
 * validated backend-side. False for an unknown node id or wrong kind.
 */
export const setNoteStyle = native<[nodeId: number, fontSize: number, color: string], boolean>(
  "setNoteStyle"
);

/**
 * Note node: commits a NodeResizer drag's final width/height, as one undo
 * step, on onResizeEnd only (never mid-drag), the same drag-then-commit-once
 * contract moveNode already has for a canvas drag. Each dimension is
 * clamped server-side to [120, 2000]. False for an unknown node id or wrong
 * kind.
 */
export const setNoteSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setNoteSize"
);

/**
 * Meter node: commits a NodeResizer drag's final width/height, as one undo
 * step, on onResizeEnd only (never mid-drag) — same contract setNoteSize
 * already establishes. Each dimension is clamped server-side to [120, 2000].
 * False for an unknown node id or wrong kind.
 */
export const setMeterSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setMeterSize"
);

// Clears a Meter's integrated loudness, LRA and true-peak max (its next audio
// block does it). Not undoable, nothing saved. See ProjectController::resetMeterLoudness.
export const resetMeterLoudness = native<[nodeId: number], boolean>("resetMeterLoudness");

/**
 * Piano roll node: commits a NodeResizer drag's final width/height, as one
 * undo step, same contract as setMeterSize. Clamped server-side to
 * [240, 4000] x [190, 4000]. False for an unknown node id or wrong kind.
 */
export const setPianoRollSize = native<[nodeId: number, width: number, height: number], boolean>(
  "setPianoRollSize"
);

/**
 * Piano roll node: stores the note grid's scroll offset in the project. View
 * state, so it adds no undo step. False for an unknown node id or wrong kind.
 */
export const setPianoRollScroll = native<[nodeId: number, x: number, y: number], boolean>(
  "setPianoRollScroll"
);

/**
 * Any node: stores its editor panel's view state (NodeDescriptor::
 * editorView), a JSON string only the frontend reads. View state, so it adds
 * no undo step. An empty string clears it. False for an unknown node id.
 */
export const setEditorView = native<[nodeId: number, view: string], boolean>("setEditorView");

/**
 * One tick of push events, coalesced by Source/App/PushEventBatch.h into a
 * single bridge emission. Each entry is the event id it would otherwise have
 * been emitted under, plus that event's own payload.
 */
interface TickBatchEntry {
  e: string;
  p: unknown;
}

// Subscribers by event id, for the batched delivery path below. Separate from
// JUCE's own listener registry because a batch arrives under one id
// ("tick-batch") and has to fan back out to the real ones.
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
 * Subscribes to a push event from C++ (§6.1's reverse direction —
 * emitEventIfBrowserIsVisible). Returns an unsubscribe function. A no-op
 * outside the native host, matching every other bridge call's contract here.
 *
 * Subscribes on BOTH delivery paths, deliberately. MainComponent's 30Hz tick
 * batches its events into one "tick-batch" emission, but the same event id
 * can also be emitted directly from an event-driven path outside a tick (a
 * plugin scan step, a MIDI hot-plug, an editor opening). A given emission
 * only ever takes one path, so listening on both delivers each exactly once
 * and no caller has to know which one it was.
 */
function onEvent<T>(eventId: string, handler: (payload: T) => void): () => void {
  if (!isNativeHost()) return () => {};

  // A throwing handler must not take the others down with it: JUCE's
  // listener loop and the tick-batch fan-out above both call handlers in a
  // plain loop, so one exception would drop the rest of that tick's events.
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

/** Fires whenever a plugin editor's visibility changes, for any reason — see ProjectController::setPluginGuiStateCallback. */
export function onPluginGuiState(handler: (e: PluginGuiStateEvent) => void): () => void {
  return onEvent("plugin-gui-state", handler);
}

/** Fires at ~30Hz for any exposed plugin param whose live value no longer matches the last-known one — see ProjectController::syncPluginParams. */
export function onParamChanged(handler: (e: ParamChangedEvent) => void): () => void {
  return onEvent("param-changed", handler);
}

/** Fires whenever a sandboxed node's crashed state changes — see ProjectController::syncPluginCrashState. */
export function onPluginCrashed(handler: (e: PluginCrashedEvent) => void): () => void {
  return onEvent("plugin-crashed", handler);
}

/** Fires during and once more at the end of a background plugin-folder sweep — see PluginDirectoryScanner. */
export function onPluginScanProgress(handler: (e: PluginScanProgressEvent) => void): () => void {
  return onEvent("plugin-scan-progress", handler);
}

/** Fires at ~30Hz with the transport's current position, in beats and in real seconds — see TransportBridge::pushTransportPositionEvent. */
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

/** Automation record: open takes' new points at ~30Hz during a run, and once on any armed/commit/notice change. See TransportBridge::pushArrangementRecordingEvent. */
export function onArrangementRecording(handler: (e: ArrangementRecordingEvent) => void): () => void {
  return onEvent("arrangement-recording", handler);
}

/** Fires at ~30Hz with every wired edge's current level — see LiveStateBridge::pushMeterUpdateEvent. */
export function onMeterUpdate(handler: (e: MeterUpdateEvent) => void): () => void {
  return onEvent("meter-update", handler);
}

/** Fires at ~30Hz with every modulated param's live post-modulation value — see LiveStateBridge::pushModulationUpdateEvent. */
export function onModulationUpdate(handler: (e: ModulationUpdateEvent) => void): () => void {
  return onEvent("modulation-update", handler);
}

/** Fires at ~30Hz with every live LFO node's current cycle position — see LiveStateBridge::pushLfoPhaseUpdateEvent. */
export function onLfoPhaseUpdate(handler: (e: LfoPhaseUpdateEvent) => void): () => void {
  return onEvent("lfo-phase-update", handler);
}

/** Fires at ~30Hz with every live Envelope node's current cycle position — see LiveStateBridge::pushEnvelopePhaseUpdateEvent. */
export function onEnvelopePhaseUpdate(handler: (e: EnvelopePhaseUpdateEvent) => void): () => void {
  return onEvent("envelope-phase-update", handler);
}

/** Fires at ~30Hz with every live CurveLfo node's current cycle position — see LiveStateBridge::pushCurveLfoPhaseUpdateEvent. */
export function onCurveLfoPhaseUpdate(handler: (e: CurveLfoPhaseUpdateEvent) => void): () => void {
  return onEvent("curve-lfo-phase-update", handler);
}

/** Fires at ~30Hz with every live Noise node's scope window — see LiveStateBridge::pushNoiseScopeUpdateEvent. */
export function onNoiseScopeUpdate(handler: (e: NoiseScopeUpdateEvent) => void): () => void {
  return onEvent("noise-scope-update", handler);
}

/** Fires at ~30Hz with every live MidiSwitch node's active/pending input — see LiveStateBridge::pushMidiSwitchUpdateEvent. */
export function onMidiSwitchUpdate(handler: (e: MidiSwitchUpdateEvent) => void): () => void {
  return onEvent("midi-switch-update", handler);
}

/** onMidiSwitchUpdate's exact analogue for AudioSwitch — see LiveStateBridge::pushAudioSwitchUpdateEvent. */
export function onAudioSwitchUpdate(handler: (e: AudioSwitchUpdateEvent) => void): () => void {
  return onEvent("audio-switch-update", handler);
}

/** Fires at ~30Hz with every live Compressor node's current gain reduction (dB) — see LiveStateBridge::pushCompressorGainReductionEvent. */
export function onCompressorGainReductionUpdate(handler: (e: CompressorGainReductionUpdateEvent) => void): () => void {
  return onEvent("compressor-gain-reduction-update", handler);
}

/** Fires at ~30Hz with every live Saturation node's peaks, Auto Gain and latency — see LiveStateBridge::pushSaturationStateEvent. */
export function onSaturationStateUpdate(handler: (e: SaturationStateUpdateEvent) => void): () => void {
  return onEvent("saturation-state-update", handler);
}

/** Fires when a live Saturation node's transfer curve changes — see LiveStateBridge::pushSaturationCurveEvent. */
export function onSaturationCurveUpdate(handler: (e: SaturationCurveUpdateEvent) => void): () => void {
  return onEvent("saturation-curve-update", handler);
}

/** Fires at ~30Hz with every live Filter node's low-res input spectrum — see LiveStateBridge::pushFilterSpectrumEvent. */
export function onFilterSpectrumUpdate(handler: (e: FilterSpectrumUpdateEvent) => void): () => void {
  return onEvent("filter-spectrum-update", handler);
}

/** Fires at ~15Hz with every live Parametric EQ node's post-EQ spectrum — see LiveStateBridge::pushParametricEqSpectrumEvent. */
export function onEqSpectrumUpdate(handler: (e: EqSpectrumUpdateEvent) => void): () => void {
  return onEvent("eq-spectrum-update", handler);
}

/** Fires at ~30Hz with every live Vocoder node's band envelopes, see LiveStateBridge::pushVocoderBandEvent. */
export function onVocoderBandUpdate(handler: (e: VocoderBandUpdateEvent) => void): () => void {
  return onEvent("vocoder-band-update", handler);
}

/** Fires at ~30Hz with every live Arpeggiator's held notes and current step — see LiveStateBridge::pushArpeggiatorStateEvent. */
export function onArpeggiatorStateUpdate(handler: (e: ArpeggiatorStateUpdateEvent) => void): () => void {
  return onEvent("arpeggiator-state-update", handler);
}

/** Fires at ~30Hz with every live MIDI Clock's pulse LED — see LiveStateBridge::pushMidiClockLedEvent. */
export function onMidiClockLed(handler: (e: MidiClockLedEvent) => void): () => void {
  return onEvent("midi-clock-led", handler);
}

/** Fires at ~30Hz with every visible MIDI to Control node's outputs — see LiveStateBridge::pushMidiToControlEvent. */
export function onMidiToControlUpdate(handler: (e: MidiToControlUpdateEvent) => void): () => void {
  return onEvent("midi-to-control-update", handler);
}

/** Fires at ~30Hz with every visible MIDI Transpose / MIDI Velocity node's new Note Ons — see LiveStateBridge::pushMidiNoteActivityEvent. */
export function onMidiNoteActivityUpdate(handler: (e: MidiNoteActivityUpdateEvent) => void): () => void {
  return onEvent("midi-note-activity-update", handler);
}

/** Fires at ~30Hz with every live Looper node's transport state — see LiveStateBridge::pushLooperEvent. */
export function onLooperStateUpdate(handler: (e: LooperStateUpdateEvent) => void): () => void {
  return onEvent("looper-state-update", handler);
}

/** Fires at ~30Hz with every live Granular node's sounding grains — see LiveStateBridge::pushGranularStateEvent. */
export function onGranularStateUpdate(handler: (e: GranularStateUpdateEvent) => void): () => void {
  return onEvent("granular-state-update", handler);
}

/** Fires at ~30Hz with every live Pitch Tracker's reading and new analysis hops — see LiveStateBridge::pushPitchTrackerStateEvent. */
export function onPitchTrackerStateUpdate(handler: (e: PitchTrackerStateUpdateEvent) => void): () => void {
  return onEvent("pitch-tracker-state-update", handler);
}

/** Fires at ~30Hz with every live Envelope Follower's new display hops — see LiveStateBridge::pushEnvelopeFollowerEvent. */
export function onEnvelopeFollowerUpdate(handler: (e: EnvelopeFollowerUpdateEvent) => void): () => void {
  return onEvent("envelope-follower-update", handler);
}

/** Fires at ~30Hz with every visible Stereo Utility's goniometer and correlation — see LiveStateBridge::pushStereoUtilityEvent. */
export function onStereoUtilityUpdate(handler: (e: StereoUtilityUpdateEvent) => void): () => void {
  return onEvent("stereo-utility-update", handler);
}

/** Fires at ~30Hz with every live Meter node's own MeterProcessor readings — see LiveStateBridge::pushMeterNodeUpdateEvent. */
export function onMeterNodeUpdate(handler: (e: MeterNodeUpdateEvent) => void): () => void {
  return onEvent("meter-node-update", handler);
}

/** Fires at ~30Hz with every live Recorder node's armed/recording state, elapsed time, and Peak/RMS meter — see LiveStateBridge::pushRecorderStateEvent. */
export function onRecorderStateUpdate(handler: (e: RecorderStateUpdateEvent) => void): () => void {
  return onEvent("recorder-state-update", handler);
}

/** Fires at ~30Hz with every live Hardware Input node's post-gain Peak/RMS and whether its channels exist. See LiveStateBridge::pushHardwareInputStateEvent. */
export function onHardwareInputStateUpdate(handler: (e: HardwareInputStateUpdateEvent) => void): () => void {
  return onEvent("hardware-input-state-update", handler);
}

/** Fires at ~30Hz with every live Mixer's per-channel recording/waiting-for-bar masks — see LiveStateBridge::pushMixerRecordStateEvent. */
export function onMixerRecordStateUpdate(handler: (e: MixerRecordStateUpdateEvent) => void): () => void {
  return onEvent("mixer-record-state-update", handler);
}

/** onRecorderStateUpdate's exact analogue for MidiRecorder — see LiveStateBridge::pushMidiRecorderStateEvent. */
export function onMidiRecorderStateUpdate(handler: (e: MidiRecorderStateUpdateEvent) => void): () => void {
  return onEvent("midi-recorder-state-update", handler);
}

/** onRecorderStateUpdate's exact analogue for Resampler — see LiveStateBridge::pushResamplerStateEvent. */
export function onResamplerStateUpdate(handler: (e: ResamplerStateUpdateEvent) => void): () => void {
  return onEvent("resampler-state-update", handler);
}

/** Fires at ~30Hz with every live Sampler node's current playhead position — see LiveStateBridge::pushSamplerPlaybackEvent. */
export function onSamplerPlayback(handler: (e: SamplerPlaybackEvent) => void): () => void {
  return onEvent("sampler-playback", handler);
}

/** The sample preview player's file, playing flag and position — see FilesBridge::pushSamplePreviewEvent. */
export function onSamplePreviewUpdate(handler: (e: SamplePreviewUpdateEvent) => void): () => void {
  return onEvent("sample-preview-update", handler);
}

/** Fires at ~30Hz with every live AudioLoop node's current shared-playhead position — see LiveStateBridge::pushAudioLoopPlaybackEvent. */
export function onAudioLoopPlayback(handler: (e: AudioLoopPlaybackEvent) => void): () => void {
  return onEvent("audio-loop-playback", handler);
}

/** Fires at ~30Hz with every live Sequencer node's current pattern anchor — see LiveStateBridge::pushSequencerAnchorEvent. */
export function onSequencerAnchorUpdate(handler: (e: SequencerAnchorUpdateEvent) => void): () => void {
  return onEvent("sequencer-anchor-update", handler);
}

/** Fires at ~30Hz with every live Drum Kit node's per-pad hit counters and playheads — see LiveStateBridge::pushDrumKitUpdateEvent. */
export function onDrumKitUpdate(handler: (e: DrumKitUpdateEvent) => void): () => void {
  return onEvent("drum-kit-update", handler);
}

/** Fires only when the window's maximised state actually changes — see WindowBridge::pushWindowMaximizeChangedEventIfChanged. */
export function onWindowMaximizeChanged(handler: (e: WindowMaximizeChangedEvent) => void): () => void {
  return onEvent("window-maximize-changed", handler);
}

/** Fires at ~30Hz with the current MIDI Learn session state, if any — see MidiBridge::pushMidiLearnStateEvent. */
export function onMidiLearnState(handler: (e: MidiLearnStateEvent) => void): () => void {
  return onEvent("midi-learn-state", handler);
}

/** M-MIDI.8: fires at ~30Hz with whether a controller message arrived recently — see MidiBridge::pushMidiControllerUpdateEvent. */
export function onMidiControllerUpdate(handler: (e: MidiControllerUpdateEvent) => void): () => void {
  return onEvent("midi-controller-update", handler);
}

/**
 * M-MIDI.11: fires whenever the OS reports a MIDI device-list change (plugged/unplugged) — event-driven,
 * not a fixed-rate poll. Same shape as getMidiDeviceOptions() — see MidiBridge::pushMidiDeviceUpdateEvent.
 */
export function onMidiDeviceUpdate(handler: (e: MidiDeviceOptions) => void): () => void {
  return onEvent("midi-device-update", handler);
}

/** Fires after a double-clicked .loomproj load attempt in a running Loom — see ProjectBridge::loadProjectFromShellFile. */
export function onProjectOpened(handler: (e: ProjectOpenedEvent) => void): () => void {
  return onEvent("project-opened", handler);
}

/** Fires when a double-clicked .loomproj needs the user's OK to discard unsaved changes — see ProjectBridge::openProjectFileFromShell. */
export function onProjectOpenRequest(handler: (e: ProjectOpenRequestEvent) => void): () => void {
  return onEvent("project-open-request", handler);
}

// --- Settings > Sync: Ableton Link and external MIDI clock (SyncBridge) ---

export type SyncSource = "internal" | "link" | "midiClock";

/** "sync-state": what leads the tempo and how it is doing. Pushed when it changes. */
export interface ExternalSyncState {
  source: SyncSource;
  /** The tempo the source plays the song at, 0 while the project tempo applies. */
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
