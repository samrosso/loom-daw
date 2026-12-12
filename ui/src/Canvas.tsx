/**
 * The node canvas. Turns user gestures into store actions.
 * The store owns bridge calls and refresh.
 */
import { memo, useCallback, useEffect, useRef, useState, type ComponentType } from "react";
import {
  ReactFlow,
  Background,
  Controls,
  ControlButton,
  MiniMap,
  Panel,
  useReactFlow,
  useStoreApi,
  type NodeChange,
  type NodePositionChange,
  type EdgeChange,
  type InternalNode,
  type Connection,
  type FinalConnectionState,
  type OnNodeDrag,
  type NodeMouseHandler,
  type NodeProps,
  type Viewport,
} from "@xyflow/react";
import "@xyflow/react/dist/style.css";
import { useGraphStore, useNodesIgnoringPosition, CANVAS_GRID_SIZE, type LoomEdge, type LoomNode } from "@/store";
import { PROJECT_LOADED_EVENT } from "@/store/filesSlice";
import { freezeLocksEdge, isFrozen } from "@/lib/freezeLock";
import { DeviceNode } from "@/nodes/DeviceNode";
import { PluginDeviceNode } from "@/nodes/PluginDeviceNode";
import { PianoRollNode } from "@/nodes/PianoRollNode";
import { AudioLoopNode } from "@/nodes/AudioLoopNode";
import { SequencerNode } from "@/nodes/SequencerNode";
import { SamplerNode } from "@/nodes/SamplerNode";
import { DrumKitNode } from "@/nodes/DrumKitNode";
import { DrumSynthNode } from "@/nodes/DrumSynthNode";
import { DrumPatternNode } from "@/nodes/DrumPatternNode";
import { PianoInputNode } from "@/nodes/PianoInputNode";
import { MidiOutputNode } from "@/nodes/MidiOutputNode";
import { HardwareInputNode } from "@/nodes/HardwareInputNode";
import { GroupNode } from "@/nodes/GroupNode";
import { GroupIONode } from "@/nodes/GroupIONode";
import { LfoNode } from "@/nodes/LfoNode";
import { EnvelopeNode } from "@/nodes/EnvelopeNode";
import { EnvelopeFollowerNode } from "@/nodes/EnvelopeFollowerNode";
import { StereoUtilityNode } from "@/nodes/StereoUtilityNode";
import { PitchShifterNode } from "@/nodes/PitchShifterNode";
import { CurveLfoNode } from "@/nodes/CurveLfoNode";
import { NoiseNode } from "@/nodes/NoiseNode";
import { ModFxNode } from "@/nodes/ModFxNode";
import { SaturationNode } from "@/nodes/SaturationNode";
import { ScaleFitNode } from "@/nodes/ScaleFitNode";
import { MidiTransposeNode } from "@/nodes/MidiTransposeNode";
import { MidiVelocityNode } from "@/nodes/MidiVelocityNode";
import { ArpeggiatorNode } from "@/nodes/ArpeggiatorNode";
import { ChordNode } from "@/nodes/ChordNode";
import { MidiClockNode } from "@/nodes/MidiClockNode";
import { MidiToControlNode } from "@/nodes/MidiToControlNode";
import { LooperNode } from "@/nodes/LooperNode";
import { GranularNode } from "@/nodes/GranularNode";
import { MathNode } from "@/nodes/MathNode";
import { MidiSplitterNode } from "@/nodes/MidiSplitterNode";
import { FilterNode } from "@/nodes/FilterNode";
import { ParametricEqNode } from "@/nodes/ParametricEqNode";
import { OscillatorNode } from "@/nodes/OscillatorNode";
import { CompressorNode } from "@/nodes/CompressorNode";
import { LimiterNode } from "@/nodes/LimiterNode";
import { TunnelNode } from "@/nodes/TunnelNode";
import { GateNode } from "@/nodes/GateNode";
import { VocoderNode } from "@/nodes/VocoderNode";
import { PitchTrackerNode } from "@/nodes/PitchTrackerNode";
import { MixerNode } from "@/nodes/MixerNode";
import { MeterNode } from "@/nodes/MeterNode";
import { OutputNode } from "@/nodes/OutputNode";
import { MidiSwitchNode } from "@/nodes/MidiSwitchNode";
import { AudioSwitchNode } from "@/nodes/AudioSwitchNode";
import { ModSwitchNode } from "@/nodes/ModSwitchNode";
import { DelayNode } from "@/nodes/DelayNode";
import { ReverbNode } from "@/nodes/ReverbNode";
import { MacroNode } from "@/nodes/MacroNode";
import { ButtonMacroNode } from "@/nodes/ButtonMacroNode";
import { BandSplitterNode } from "@/nodes/BandSplitterNode";
import { RecorderNode } from "@/nodes/RecorderNode";
import { MidiRecorderNode } from "@/nodes/MidiRecorderNode";
import { ResamplerNode } from "@/nodes/ResamplerNode";
import { NoteNode } from "@/nodes/NoteNode";
import { LevelEdge } from "@/edges/LevelEdge";
import { SignalField } from "@/signalField/SignalField";
import { LiveOverlayCanvas, LiveOverlayProvider, LiveWiresCanvas } from "@/live/overlay/LiveOverlayReact";
import { perfFlags, tokenColor } from "@/live/overlay/slotStyle";
import { useFitClip } from "@/lib/fitClip";
import { useCompositedViewport } from "@/lib/compositedViewport";
import { notifyVizRescale } from "@/lib/viz/vizRescale";
import { setCanvasCamera } from "@/lib/canvasCamera";
import { LiveVisibility } from "@/live/visibility";
import { PortConnectPreview } from "@/PortConnectPreview";
import { DebugOverlay } from "@/DebugOverlay";
import {
  DRAG_MIME_TYPE,
  DRAG_PLUGIN_ID_MIME_TYPE,
  DRAG_MIDI_PATH_MIME_TYPE,
  DRAG_PRESET_PATH_MIME_TYPE,
  DRAG_PROJECT_ITEMS_MIME_TYPE,
  DRAG_SAMPLE_PATH_MIME_TYPE,
  type ProjectDragPayload,
  draggingKind,
  type DragKind,
} from "@/Palette";
import * as ContextMenu from "@/lib/ContextMenu";
import * as CanvasMenus from "@/CanvasMenus";
import { findSpliceCandidate, rectIntersectsAnyEdge, type Rect } from "@/lib/edgeSplice";
import { findDroppedMidiFile, isExternalFileDrag, stageDroppedMidiFile } from "@/lib/externalMidiDrop";
import { findNearestCompatiblePort, readHandleElement } from "@/lib/nearestPort";
import { isTextEntry } from "@/lib/textEntry";
import { PALETTE_KINDS, type NodeDescriptor, type PaletteNodeKind, type PortKind } from "@/types";

const panAnimationEnabled = () => perfFlags.panAnimation;

type MenuTarget =
  | { type: "node"; id: number }
  // Two or more nodes. ids are scoped to visibleIds.
  | { type: "selection"; ids: number[] }
  | { type: "edge"; id: number }
  | { type: "pane"; position: { x: number; y: number } }
  // Ctrl-drag a cable into the void.
  // compatibleKinds is computed once at drop time.
  | {
      type: "connect-void";
      position: { x: number; y: number };
      fromNodeId: string;
      fromHandleId: string;
      fromHandleType: "source" | "target";
      portKind: PortKind;
      compatibleKinds: PaletteNodeKind[];
    }
  | null;

// Port kind by `(id, direction)`, like GraphModel::findPort.
// Group boundary ports reuse ids on both sides.
function findPortKind(
  nodes: LoomNode[],
  nodeId: string,
  handleId: string,
  direction: "in" | "out"
): PortKind | undefined {
  return nodes
    .find((n) => n.id === nodeId)
    ?.data.ports.find((p) => String(p.id) === handleId && p.direction === direction)?.kind;
}

// null until React Flow has measured the node.
function nodeRect(node: LoomNode): Rect | null {
  const { width, height } = node.measured ?? {};
  if (width == null || height == null) return null;
  return { x: node.position.x, y: node.position.y, width, height };
}

// Port shapes for the palette drag splice preview.
// Preview only. The real splice uses the created node.
// A stale entry only mis-highlights.
const PALETTE_KIND_PORTS: Record<PaletteNodeKind, { in: PortKind[]; out: PortKind[] }> = {
  gain: { in: ["audio"], out: ["audio"] },
  pan: { in: ["audio"], out: ["audio"] },
  mixer: { in: ["audio"], out: ["audio"] },
  output: { in: ["audio"], out: [] },
  pianoroll: { in: [], out: ["midi"] },
  // Trigger is its one MIDI in.
  sequencer: { in: ["midi"], out: ["midi"] },
  // Hardware controller source.
  pianoInput: { in: [], out: ["midi"] },
  // Hardware destination.
  midiOutput: { in: ["midi"], out: [] },
  // Device input channels.
  hardwareInput: { in: [], out: ["audio"] },
  // No ports until a plugin is picked, so no splicing.
  plugin: { in: [], out: [] },
  sampler: { in: ["midi"], out: ["audio"] },
  drumKit: { in: ["midi"], out: ["audio"] },
  drumSynth: { in: ["midi"], out: ["audio"] },
  drumPattern: { in: ["midi"], out: ["midi"] },
  // Audio Out, plus the Env and Gate Control outs.
  oscillator: { in: ["midi", "audio"], out: ["audio", "control"] },
  filter: { in: ["audio"], out: ["audio"] },
  compressor: { in: ["audio"], out: ["audio"] },
  limiter: { in: ["audio"], out: ["audio"] },
  // New tunnels start on Audio.
  tunnelIn: { in: ["audio"], out: [] },
  tunnelOut: { in: [], out: ["audio"] },
  // Sidechain not listed.
  gate: { in: ["audio"], out: ["audio"] },
  // Carrier splices. Modulator not listed.
  vocoder: { in: ["audio"], out: ["audio"] },
  pitchTracker: { in: ["audio"], out: ["midi"] },
  parametricEq: { in: ["audio"], out: ["audio"] },
  // Sidechain In not listed.
  saturation: { in: ["audio"], out: ["audio"] },
  chorus: { in: ["audio"], out: ["audio"] },
  phaser: { in: ["audio"], out: ["audio"] },
  flanger: { in: ["audio"], out: ["audio"] },
  pitchShifter: { in: ["audio"], out: ["audio"] },
  reverb: { in: ["audio"], out: ["audio"] },
  stereoutility: { in: ["audio"], out: ["audio"] },
  meter: { in: ["audio"], out: ["audio"] },
  lfo: { in: ["midi"], out: ["control"] },
  // Control Mod Out plus MIDI Retrigger In, like lfo.
  envelope: { in: ["midi"], out: ["control"] },
  curveLfo: { in: ["midi"], out: ["control"] },
  // Audio in, smoothed level out as Control. No audio out.
  envelopeFollower: { in: ["audio"], out: ["control"] },
  // MIDI in, five Control outs.
  midiToControl: { in: ["midi"], out: ["control"] },
  // Spawns with 2 inputs.
  midiSwitch: { in: ["midi"], out: ["midi"] },
  // Spawns with 2 inputs. Trigger In omitted.
  audioSwitch: { in: ["audio"], out: ["audio"] },
  modSwitch: { in: ["control"], out: ["control"] },
  // Control Mod Out plus MIDI Retrigger In, like lfo.
  noiseModulator: { in: ["midi"], out: ["control"] },
  scaleFit: { in: ["midi"], out: ["midi"] },
  chord: { in: ["midi"], out: ["midi"] },
  arpeggiator: { in: ["midi"], out: ["midi"] },
  // Shifts note pitch by fixed semitones.
  // See MidiTransposeProcessor.h.
  midiTranspose: { in: ["midi"], out: ["midi"] },
  // Reshapes Note On velocity, see MidiVelocityProcessor.h.
  midiVelocity: { in: ["midi"], out: ["midi"] },
  // Clock pulse generator with a Reset input, see MidiClockProcessor.h.
  midiClock: { in: ["midi"], out: ["midi"] },
  // Spawns with two MIDI Outs, grown on the node itself.
  midiSplitter: { in: ["midi"], out: ["midi"] },
  delay: { in: ["audio"], out: ["audio"] },
  // No inputs, so never spliced into a cable.
  macro: { in: [], out: ["control"] },
  // 2..8 Control Ins into one Out. See MathProcessor.h.
  math: { in: ["control"], out: ["control"] },
  granular: { in: ["midi", "audio"], out: ["audio"] },
  // Same as macro. Buttons output Control and MIDI.
  buttonMacro: { in: [], out: ["control", "midi"] },
  // Low, Mid and High outs.
  bandsplitter: { in: ["audio"], out: ["audio", "audio", "audio"] },
  // Left and Right mono outs.
  stereosplitter: { in: ["audio"], out: ["audio", "audio"] },
  // Left and Right mono ins.
  stereomerger: { in: ["audio", "audio"], out: ["audio"] },
  // Equal-power crossfader.
  fade: { in: ["audio", "audio"], out: ["audio"] },
  // Stereo audio passthrough, like gain and pan.
  // See Source/Nodes/RecorderProcessor.h.
  recorder: { in: ["audio"], out: ["audio"] },
  // MIDI passthrough, like scaleFit and midiTranspose.
  // See Source/Nodes/MidiRecorderProcessor.h.
  midiRecorder: { in: ["midi"], out: ["midi"] },
  // Audio and Trigger ins are both real.
  resampler: { in: ["audio", "midi"], out: ["audio"] },
  looper: { in: ["audio", "midi"], out: ["audio"] },
  // Master plus one track out. More grow live.
  audioLoop: { in: ["midi"], out: ["audio", "audio"] },
  // No ports, so never a splice candidate.
  note: { in: [], out: [] },
};

// Only for the drag preview hit-test.
const PALETTE_PREVIEW_SIZE = { width: 192, height: 90 };

function paletteKindNode(kind: PaletteNodeKind): NodeDescriptor {
  const shape = PALETTE_KIND_PORTS[kind];
  let nextPortId = 1;
  return {
    id: -1,
    kind,
    x: 0,
    y: 0,
    parentGroupId: 0,
    ports: [
      ...shape.in.map((k) => ({ id: nextPortId++, name: "", kind: k, direction: "in" as const, channels: 2 })),
      ...shape.out.map((k) => ({ id: nextPortId++, name: "", kind: k, direction: "out" as const, channels: 2 })),
    ],
    params: [],
  };
}

// Frames to wait for a new node's measured size.
// One frame is not always enough.
const MEASURE_RETRY_FRAMES = 5;

function withMeasuredNode(
  getInternalNode: (id: string) => InternalNode | undefined,
  id: string,
  attempt: number,
  onMeasured: (internal: InternalNode, width: number, height: number) => void
) {
  const internal = getInternalNode(id);
  const { width, height } = internal?.measured ?? {};
  if (internal && width != null && height != null) {
    onMeasured(internal, width, height);
    return;
  }
  if (attempt >= MEASURE_RETRY_FRAMES) return;
  requestAnimationFrame(() => withMeasuredNode(getInternalNode, id, attempt + 1, onMeasured));
}

// Palette double-click placement.
// Rings outward until no wire or node is hit.
// Falls back to centre on dense canvases.
const CENTER_ADD_RING_STEP = 48;
const CENTER_ADD_MAX_RADIUS = 720;
const CENTER_ADD_NODE_GAP = 16;
// Typical node size. The splice probe is far smaller.
const CENTER_ADD_FOOTPRINT = { width: 240, height: 300 };

function rectsOverlap(a: Rect, b: Rect): boolean {
  return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

function findClearCenterPosition(
  center: { x: number; y: number },
  edges: LoomEdge[],
  nodeIds: string[],
  getInternalNode: (id: string) => InternalNode | undefined
): { x: number; y: number } {
  const { width, height } = PALETTE_PREVIEW_SIZE;
  const topLeftOf = (cx: number, cy: number) => ({ x: cx - width / 2, y: cy - height / 2 });
  const rectAt = (cx: number, cy: number): Rect => ({ ...topLeftOf(cx, cy), width, height });
  const gap = CENTER_ADD_NODE_GAP;
  const nodeRects: Rect[] = [];
  for (const id of nodeIds) {
    const internal = getInternalNode(id);
    const { width: w, height: h } = internal?.measured ?? {};
    if (!internal || w == null || h == null) continue;
    const p = internal.internals.positionAbsolute;
    nodeRects.push({ x: p.x - gap, y: p.y - gap, width: w + 2 * gap, height: h + 2 * gap });
  }
  const isClear = (cx: number, cy: number) => {
    const footprint = { ...topLeftOf(cx, cy), ...CENTER_ADD_FOOTPRINT };
    if (nodeRects.some((r) => rectsOverlap(footprint, r))) return false;
    return !rectIntersectsAnyEdge(rectAt(cx, cy), edges, getInternalNode);
  };

  if (isClear(center.x, center.y)) return topLeftOf(center.x, center.y);

  for (let radius = CENTER_ADD_RING_STEP; radius <= CENTER_ADD_MAX_RADIUS; radius += CENTER_ADD_RING_STEP) {
    const directions = Math.max(8, Math.round((2 * Math.PI * radius) / CENTER_ADD_RING_STEP));
    for (let i = 0; i < directions; i++) {
      const angle = (i / directions) * 2 * Math.PI;
      const cx = center.x + Math.cos(angle) * radius;
      const cy = center.y + Math.sin(angle) * radius;
      if (isClear(cx, cy)) return topLeftOf(cx, cy);
    }
  }

  return topLeftOf(center.x, center.y);
}

// Exported for OverviewCanvas.tsx.
// No renderer reads positions, so memo ignores them.
// Otherwise every drag frame re-renders the node.
const IGNORED_NODE_PROPS = new Set(["positionAbsoluteX", "positionAbsoluteY"]);
function nodePropsEqual(a: Record<string, unknown>, b: Record<string, unknown>): boolean {
  for (const k in a) if (!IGNORED_NODE_PROPS.has(k) && !Object.is(a[k], b[k])) return false;
  for (const k in b) if (!(k in a)) return false;
  return true;
}
function ignoringPosition<T extends Record<string, ComponentType<NodeProps<LoomNode>>>>(types: T): T {
  return Object.fromEntries(
    Object.entries(types).map(([kind, Component]) => [kind, memo(Component, nodePropsEqual)]),
  ) as unknown as T;
}

export const nodeTypes = ignoringPosition({
  device: DeviceNode,
  plugin: PluginDeviceNode,
  pianoroll: PianoRollNode,
  sequencer: SequencerNode,
  pianoInput: PianoInputNode,
  midiOutput: MidiOutputNode,
  hardwareInput: HardwareInputNode,
  sampler: SamplerNode,
  drumKit: DrumKitNode,
  drumSynth: DrumSynthNode,
  drumPattern: DrumPatternNode,
  nodegroup: GroupNode,
  groupio: GroupIONode,
  lfo: LfoNode,
  envelope: EnvelopeNode,
  envelopeFollower: EnvelopeFollowerNode,
  stereoutility: StereoUtilityNode,
  pitchShifter: PitchShifterNode,
  curveLfo: CurveLfoNode,
  noiseModulator: NoiseNode,
  modFx: ModFxNode,
  scaleFit: ScaleFitNode,
  midiTranspose: MidiTransposeNode,
  midiVelocity: MidiVelocityNode,
  arpeggiator: ArpeggiatorNode,
  chord: ChordNode,
  midiClock: MidiClockNode,
  midiToControl: MidiToControlNode,
  looper: LooperNode,
  filter: FilterNode,
  parametricEq: ParametricEqNode,
  compressor: CompressorNode,
  saturation: SaturationNode,
  limiter: LimiterNode,
  gate: GateNode,
  vocoder: VocoderNode,
  tunnel: TunnelNode,
  pitchTracker: PitchTrackerNode,
  oscillator: OscillatorNode,
  mixer: MixerNode,
  meter: MeterNode,
  outputnode: OutputNode,
  midiSwitch: MidiSwitchNode,
  audioSwitch: AudioSwitchNode,
  modSwitch: ModSwitchNode,
  delay: DelayNode,
  reverb: ReverbNode,
  macro: MacroNode,
  math: MathNode,
  midiSplitter: MidiSplitterNode,
  granular: GranularNode,
  buttonMacro: ButtonMacroNode,
  bandsplitter: BandSplitterNode,
  recorder: RecorderNode,
  midiRecorder: MidiRecorderNode,
  resampler: ResamplerNode,
  audioLoop: AudioLoopNode,
  note: NoteNode,
});

// "level" is the only edge renderer.
const edgeTypes = {
  level: LevelEdge,
};

// Breadcrumb for groupViewStack.
// Reads the full node list: ancestors are out of scope.
function GroupBreadcrumb() {
  const nodes = useNodesIgnoringPosition();
  const groupViewStack = useGraphStore((s) => s.groupViewStack);
  const exitToDepth = useGraphStore((s) => s.exitToDepth);

  if (groupViewStack.length === 0) return null;

  const crumbs = groupViewStack.map((id) => {
    const node = nodes.find((n) => n.id === String(id));
    return (node?.data.name?.trim() || "Group") as string;
  });

  return (
    <div className="group-breadcrumb">
      <button
        type="button"
        onClick={() => exitToDepth(0)}
        className="group-breadcrumb__crumb"
      >
        Root
      </button>
      {crumbs.map((label, i) => (
        <span key={i} className="group-breadcrumb__item">
          <span className="group-breadcrumb__separator">/</span>
          <button
            type="button"
            onClick={() => exitToDepth(i + 1)}
            disabled={i === crumbs.length - 1}
            className={
              i === crumbs.length - 1
                ? "group-breadcrumb__crumb group-breadcrumb__crumb--current"
                : "group-breadcrumb__crumb"
            }
          >
            {label}
          </button>
        </span>
      ))}
    </div>
  );
}

// Static ReactFlow props, hoisted to keep identity.
// Changed identities wake every subscriber.
// Bare "x" only, so Ctrl+X never deletes.
const DELETE_KEY_CODES = ["Backspace", "Delete", "x"];
const FIT_VIEW_OPTIONS = { padding: 0.75 };
// Hides React Flow's corner attribution link.
const PRO_OPTIONS = { hideAttribution: true };
const SNAP_GRID: [number, number] = [CANVAS_GRID_SIZE, CANVAS_GRID_SIZE];
// Dots only, drawn over the Signal Field canvas.
// zIndex lifted from React Flow's -1.
const BACKGROUND_STYLE = { zIndex: 0 };
// Own component, so the grid toggle re-renders only this.
function CanvasGridDots() {
  const visible = useGraphStore((s) => s.canvasGridVisible);
  if (!visible) return null;
  return <Background gap={CANVAS_GRID_SIZE} color={tokenColor("neutral-700")} bgColor="transparent" style={BACKGROUND_STYLE} />;
}
const BACKGROUND_ELEMENT = <CanvasGridDots />;
const SIGNAL_FIELD_ELEMENT = <SignalField />;
const LIVE_WIRES_ELEMENT = <LiveWiresCanvas />;
const LIVE_OVERLAY_ELEMENT = <LiveOverlayCanvas />;
// Reports visible items so the backend skips the rest.
const LIVE_VISIBILITY_ELEMENT = <LiveVisibility />;
// Own component, so toggles don't re-render the canvas.
function CanvasControls() {
  const minimapVisible = useGraphStore((s) => s.minimapVisible);
  const toggleMinimap = useGraphStore((s) => s.toggleMinimap);
  return (
    <>
      <Controls>
        <ControlButton
          onClick={toggleMinimap}
          className={minimapVisible ? undefined : "canvas-minimap-toggle--off"}
          title={minimapVisible ? "Hide minimap" : "Show minimap"}
          aria-label={minimapVisible ? "Hide minimap" : "Show minimap"}
          aria-pressed={minimapVisible}
        >
          <svg viewBox="0 0 16 16" xmlns="http://www.w3.org/2000/svg">
            <path
              fillRule="evenodd"
              d="M1 2h14v12H1V2zm1.5 1.5v9h11v-9h-11zM8 8h4.5v3.5H8V8z"
            />
          </svg>
        </ControlButton>
      </Controls>
      {minimapVisible && <MiniMap pannable zoomable />}
    </>
  );
}
const CONTROLS_ELEMENT = <CanvasControls />;
const DEBUG_OVERLAY_ELEMENT = <DebugOverlay />;
const BREADCRUMB_ELEMENT = (
  <Panel position="top-left">
    <GroupBreadcrumb />
  </Panel>
);

// Throttle: the hit test forces a synchronous layout.
const SPLICE_HIT_TEST_INTERVAL_MS = 100;

// Keeps array identity when elements are unchanged.
function keepIfSame<T>(prev: T[], next: T[]): T[] {
  if (prev.length !== next.length) return next;
  for (let i = 0; i < next.length; i++) if (prev[i] !== next[i]) return next;
  return prev;
}

// Box select: turns deselects of the base back.
function keepBaseSelected<C extends NodeChange<LoomNode> | EdgeChange<LoomEdge>>(
  changes: C[],
  base: Set<string>
): C[] {
  return changes.map((c) =>
    c.type === "select" && !c.selected && base.has(c.id) ? { ...c, selected: true } : c
  );
}

export function Canvas() {
  const nodes = useGraphStore((s) => s.nodes);
  const edges = useGraphStore((s) => s.edges);
  const onNodesChange = useGraphStore((s) => s.onNodesChange);
  const onEdgesChange = useGraphStore((s) => s.onEdgesChange);
  const onConnect = useGraphStore((s) => s.onConnect);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);
  const setSpliceCandidateEdge = useGraphStore((s) => s.setSpliceCandidateEdge);
  const setPendingDeleteEdge = useGraphStore((s) => s.setPendingDeleteEdge);
  const trySpliceOntoEdge = useGraphStore((s) => s.trySpliceOntoEdge);
  const onNodesDelete = useGraphStore((s) => s.onNodesDelete);
  const onEdgesDelete = useGraphStore((s) => s.onEdgesDelete);
  const deleteEdge = useGraphStore((s) => s.deleteEdge);
  const addNodeAt = useGraphStore((s) => s.addNodeAt);
  const createEmptyGroup = useGraphStore((s) => s.createEmptyGroup);
  const addGroupFromPreset = useGraphStore((s) => s.addGroupFromPreset);
  const undo = useGraphStore((s) => s.undo);
  const redo = useGraphStore((s) => s.redo);
  const duplicateNodes = useGraphStore((s) => s.duplicateNodes);
  const copySelection = useGraphStore((s) => s.copySelection);
  const pasteClipboard = useGraphStore((s) => s.pasteClipboard);
  const selectAll = useGraphStore((s) => s.selectAll);
  const deselectAll = useGraphStore((s) => s.deselectAll);
  const dissolveNode = useGraphStore((s) => s.dissolveNode);
  const togglePalette = useGraphStore((s) => s.togglePalette);
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const play = useGraphStore((s) => s.play);
  const stop = useGraphStore((s) => s.stop);
  const groupViewStack = useGraphStore((s) => s.groupViewStack);
  const groupSelection = useGraphStore((s) => s.groupSelection);
  const snapToGridEnabled = useGraphStore((s) => s.snapToGridEnabled);
  const pendingRevealNodeId = useGraphStore((s) => s.pendingRevealNodeId);
  const consumePendingReveal = useGraphStore((s) => s.consumePendingReveal);
  const pendingCenterAdd = useGraphStore((s) => s.pendingCenterAdd);
  const consumePendingCenterAdd = useGraphStore((s) => s.consumePendingCenterAdd);
  const setLastError = useGraphStore((s) => s.setLastError);

  const [menuTarget, setMenuTarget] = useState<MenuTarget>(null);

  // Visible means parentGroupId equals the current scope.
  // Cheap filters, deliberately unmemoized.
  // Edges never cross scopes, so no boundary synthesis.
  const scopeId = groupViewStack.length > 0 ? groupViewStack[groupViewStack.length - 1] : 0;
  const visibleNodes = nodes.filter((n) => (n.data.parentGroupId || 0) === scopeId);
  const visibleIds = new Set(visibleNodes.map((n) => n.id));
  // Keep identity so drag ticks don't pass new edges.
  const visibleEdgesRef = useRef<LoomEdge[]>([]);
  const visibleEdges = keepIfSame(
    visibleEdgesRef.current,
    edges.filter((e) => visibleIds.has(e.source) && visibleIds.has(e.target))
  );
  visibleEdgesRef.current = visibleEdges;
  // Latest render scope, for handlers that mustn't re-bind mid-drag.
  const visibleNodesRef = useRef(visibleNodes);
  visibleNodesRef.current = visibleNodes;
  const visibleIdsRef = useRef(visibleIds);
  visibleIdsRef.current = visibleIds;

  // onConnect gives no event, so Shift is tracked here.
  const shiftHeldRef = useRef(false);

  // Target for the synthetic 'contextmenu' event.
  const canvasDivRef = useRef<HTMLDivElement>(null);
  useFitClip(canvasDivRef);
  // Pans and zooms run on the compositor; see compositedViewport.ts.
  const { onMoveStart: handleMoveStart, onMoveEnd: handleMoveEnd } = useCompositedViewport(
    canvasDivRef,
    panAnimationEnabled,
  );

  const { screenToFlowPosition, getInternalNode, setCenter, getViewport, setViewport, fitView } =
    useReactFlow<LoomNode, LoomEdge>();

  // Per-scope camera memory, session only.
  // Reveal-in-graph skips the restore.
  // Declared before the reveal effect, so it runs first.
  const scopeViewportsRef = useRef(new Map<number, Viewport>());
  const prevScopeIdRef = useRef(scopeId);
  useEffect(() => {
    const prevScopeId = prevScopeIdRef.current;
    if (prevScopeId === scopeId) return;
    prevScopeIdRef.current = scopeId;
    scopeViewportsRef.current.set(prevScopeId, getViewport());
    if (useGraphStore.getState().pendingRevealNodeId !== null) return;
    const saved = scopeViewportsRef.current.get(scopeId);
    if (saved) {
      void setViewport(saved);
      return;
    }
    // Wait a frame so nodes are measured.
    const raf = requestAnimationFrame(() => void fitView(FIT_VIEW_OPTIONS));
    return () => cancelAnimationFrame(raf);
  }, [scopeId, getViewport, setViewport, fitView]);

  useEffect(() => {
    setCanvasCamera({ getViewport, setViewport, fitView });
    return () => setCanvasCamera(null);
  }, [getViewport, setViewport, fitView]);

// ShotDirector.tsx frames one node at a time.
  useEffect(() => {
    const onFit = (e: Event) => void fitView({ ...FIT_VIEW_OPTIONS, ...(e as CustomEvent<object>).detail });
    window.addEventListener("loom:fit-view", onFit);
    return () => window.removeEventListener("loom:fit-view", onFit);
  }, [fitView]);

  // Queued fitView waits for the new nodes' measurement.
  useEffect(() => {
    const onLoaded = () => {
      scopeViewportsRef.current.clear();
      void fitView(FIT_VIEW_OPTIONS);
    };
    window.addEventListener(PROJECT_LOADED_EVENT, onLoaded);
    return () => window.removeEventListener(PROJECT_LOADED_EVENT, onLoaded);
  }, [fitView]);

  // Mirrors the backend's same-kind rule.
  // Otherwise React Flow snaps to wrong-kind handles.
  // Direction is already enforced by strict connectionMode.
  const isValidConnection = useCallback(
    (connection: Connection | LoomEdge) => {
      const { source, sourceHandle, target, targetHandle } = connection;
      if (source == null || target == null || sourceHandle == null || targetHandle == null) return false;
      // Filter by direction too: Group ports reuse ids.
      const { nodes } = useGraphStore.getState();
      const byId = (id: string) => nodes.find((n) => n.id === id)?.data;
      if (freezeLocksEdge(byId(source), byId(target))) return false;   // a frozen set refuses it
      const sourceKind = findPortKind(nodes, source, sourceHandle, "out");
      const targetKind = findPortKind(nodes, target, targetHandle, "in");
      return sourceKind !== undefined && sourceKind === targetKind;
    },
    []
  );

  // React Flow removes before the bridge answers.
  // So hold back frozen nodes and locked wires.
  // Wires of deleted nodes stay listed.
  const handleBeforeDelete = useCallback(
    async ({ nodes: toDelete, edges: toDeleteEdges }: { nodes: LoomNode[]; edges: LoomEdge[] }) => {
      // React Flow's delete keys also fire inside dialogs.
      if (document.querySelector(".panel-dialog__overlay")) return false;
      const nodes = toDelete.filter((n) => !isFrozen(n.data));
      const goingIds = new Set(nodes.map((n) => n.id));
      const all = useGraphStore.getState().nodes;
      const byId = (id: string) => all.find((n) => n.id === id)?.data;
      // Keep a held node's wire unless selected and unlocked.
      const edges = toDeleteEdges.filter(
        (e) =>
          goingIds.has(e.source) ||
          goingIds.has(e.target) ||
          (!!e.selected && !freezeLocksEdge(byId(e.source), byId(e.target)))
      );
      return { nodes, edges };
    },
    []
  );

  // Ctrl-drag into the void opens compatible kinds.
  // Fires on every drag end, so bail early.
  const handleConnectEnd = useCallback(
    (event: MouseEvent | TouchEvent, connectionState: FinalConnectionState) => {
      if (connectionState.toHandle || !connectionState.fromHandle) return;
      if (!("ctrlKey" in event) || !event.ctrlKey) return;

      const { nodeId: fromNodeId, id: fromHandleId, type: fromHandleType } = connectionState.fromHandle;
      if (fromHandleId == null) return;
      const portKind = findPortKind(
        useGraphStore.getState().nodes,
        fromNodeId,
        fromHandleId,
        fromHandleType === "source" ? "out" : "in"
      );
      if (!portKind) return;

      // The new node needs the opposite direction.
      const wantDirection = fromHandleType === "source" ? "in" : "out";
      const compatibleKinds = PALETTE_KINDS.filter((k) => PALETTE_KIND_PORTS[k][wantDirection].includes(portKind));
      if (compatibleKinds.length === 0) return;

      const clientX = "clientX" in event ? event.clientX : (event.changedTouches[0]?.clientX ?? 0);
      const clientY = "clientY" in event ? event.clientY : (event.changedTouches[0]?.clientY ?? 0);

      setMenuTarget({
        type: "connect-void",
        position: screenToFlowPosition({ x: clientX, y: clientY }),
        fromNodeId,
        fromHandleId,
        fromHandleType,
        portKind,
        compatibleKinds,
      });
      // Radix opens only on a real 'contextmenu' event.
      // Dispatched above the Pane, so it can't retrigger.
      canvasDivRef.current?.dispatchEvent(
        new MouseEvent("contextmenu", { bubbles: true, cancelable: true, clientX, clientY })
      );
    },
    [screenToFlowPosition]
  );

  // Places `kind`, then wires its first matching port.
  // Only the real descriptor knows the actual ports.
  const handleConnectVoidAddNode = useCallback(
    async (kind: PaletteNodeKind, target: Extract<MenuTarget, { type: "connect-void" }>) => {
      const newId = await addNodeAt(kind, target.position);
      if (newId === 0) return;
      const newNode = useGraphStore.getState().nodes.find((n) => n.id === String(newId));
      const wantDirection = target.fromHandleType === "source" ? "in" : "out";
      const matchPort = newNode?.data.ports.find((p) => p.direction === wantDirection && p.kind === target.portKind);
      if (!matchPort) return;

      const connection: Connection =
        target.fromHandleType === "source"
          ? {
              source: target.fromNodeId,
              sourceHandle: target.fromHandleId,
              target: String(newId),
              targetHandle: String(matchPort.id),
            }
          : {
              source: String(newId),
              sourceHandle: String(matchPort.id),
              target: target.fromNodeId,
              targetHandle: target.fromHandleId,
            };
      await onConnect(connection);
    },
    [addNodeAt, onConnect]
  );

  // Ctrl+click a port wires the nearest compatible one.
  //
  // Capture phase on the canvas div, not per Handle.
  // That beats connectOnClick and jitter-started drags.
  //
  // Must be pointerdown, not mousedown.
  // The Pane's Ctrl box-select calls preventDefault on pointerdown.
  // That silently suppresses mousedown and click.
  // The failure looks intermittent, depending on key state.
  const isCtrlPortGesture = (event: React.MouseEvent): Element | null => {
    if (!event.ctrlKey || event.button !== 0) return null;
    return event.target instanceof Element ? event.target.closest(".react-flow__handle") : null;
  };

  const handlePortPointerDownCapture = (event: React.PointerEvent) => {
    armAdditiveBoxSelect(event);
    const handleEl = isCtrlPortGesture(event);
    if (!handleEl) return;
    const from = readHandleElement(handleEl);
    if (!from) return;

    // Always swallow, so Ctrl+click never falls through.
    event.preventDefault();
    event.stopPropagation();

    const nearest = findNearestCompatiblePort({
      from,
      nodes: visibleNodes.map((n) => n.data),
      edges: visibleEdges,
      getInternalNode,
    });
    if (!nearest) {
      setLastError("No compatible port to connect to.");
      return;
    }

    const connection: Connection =
      from.type === "source"
        ? {
            source: from.nodeId,
            sourceHandle: from.handleId,
            target: nearest.nodeId,
            targetHandle: String(nearest.portId),
          }
        : {
            source: nearest.nodeId,
            sourceHandle: String(nearest.portId),
            target: from.nodeId,
            targetHandle: from.handleId,
          };
    // Never hot-swap: occupied inputs sum wires.
    void onConnect(connection);
  };

  // Swallow any mouse events synthesized despite preventDefault.
  const handlePortMouseEventCapture = (event: React.MouseEvent) => {
    if (!isCtrlPortGesture(event)) return;
    event.preventDefault();
    event.stopPropagation();
  };

  // Additive Ctrl+drag box select. React Flow lacks it.
  // Rewrite select:false into true for the base set.
  // Dropping changes would break group drag.
  // The Pane already mutated its internal `selected`.
  //
  // Armed before the Pane's pointerdown, disarmed before its pointerup.
  // So a plain Ctrl+click still clears selection.
  const boxSelectBaseRef = useRef<{ nodes: Set<string>; edges: Set<string> } | null>(null);
  // Only a box-made selection carries into the next box.
  // Any other selection change clears it.
  const boxOwnedRef = useRef<{ nodes: Set<string>; edges: Set<string> } | null>(null);
  const reactFlowStore = useStoreApi<LoomNode, LoomEdge>();

  // Redraw visualizers once zoom settles.
  useEffect(() => {
    let zoom = reactFlowStore.getState().transform[2];
    return reactFlowStore.subscribe((s) => {
      if (s.transform[2] === zoom) return;
      zoom = s.transform[2];
      notifyVizRescale();
    });
  }, [reactFlowStore]);

  const armAdditiveBoxSelect = (event: React.PointerEvent) => {
    if (!event.ctrlKey || event.button !== 0) return;
    const { nodes: allNodes, edges: allEdges } = useGraphStore.getState();
    const owned = boxOwnedRef.current;
    boxSelectBaseRef.current = {
      nodes: new Set(allNodes.filter((n) => n.selected && owned?.nodes.has(n.id)).map((n) => n.id)),
      edges: new Set(allEdges.filter((e) => e.selected && owned?.edges.has(e.id)).map((e) => e.id)),
    };
  };

  const disarmAdditiveBoxSelect = () => {
    boxSelectBaseRef.current = null;
  };

  // A store write reruns every selector: ~6 ms.
  // So drag moves apply once per frame, latest per node.
  const pendingMovesRef = useRef(new Map<string, NodePositionChange>());
  const moveFrameRef = useRef(0);
  const flushMoves = useCallback(() => {
    cancelAnimationFrame(moveFrameRef.current);
    moveFrameRef.current = 0;
    const pending = pendingMovesRef.current;
    if (pending.size === 0) return;
    const changes = [...pending.values()];
    pending.clear();
    onNodesChange(changes);
  }, [onNodesChange]);
  useEffect(
    () => () => {
      cancelAnimationFrame(moveFrameRef.current);
      moveFrameRef.current = 0;
    },
    []
  );

  const handleNodesChange = useCallback(
    (changes: NodeChange<LoomNode>[]) => {
      const isDragMove = (c: NodeChange<LoomNode>): c is NodePositionChange => c.type === "position" && !!c.dragging;
      if (changes.length > 0 && changes.every(isDragMove)) {
        for (const c of changes) pendingMovesRef.current.set(c.id, c);
        if (!moveFrameRef.current) moveFrameRef.current = requestAnimationFrame(flushMoves);
        return;
      }
      flushMoves();
      const base = boxSelectBaseRef.current;
      if (!base && changes.some((c) => c.type === "select")) boxOwnedRef.current = null;
      onNodesChange(base ? keepBaseSelected(changes, base.nodes) : changes);
    },
    [onNodesChange, flushMoves]
  );

  const handleEdgesChange = useCallback(
    (changes: EdgeChange<LoomEdge>[]) => {
      const base = boxSelectBaseRef.current;
      if (!base && changes.some((c) => c.type === "select")) boxOwnedRef.current = null;
      onEdgesChange(base ? keepBaseSelected(changes, base.edges) : changes);
    },
    [onEdgesChange]
  );

  // The Pane only counts the last box's nodes.
  // Deferred: it writes its value after this.
  const handleSelectionEnd = () => {
    queueMicrotask(() => {
      const { nodes: allNodes, edges: allEdges } = useGraphStore.getState();
      boxOwnedRef.current = {
        nodes: new Set(allNodes.filter((n) => n.selected).map((n) => n.id)),
        edges: new Set(allEdges.filter((e) => e.selected).map((e) => e.id)),
      };
      if (allNodes.some((n) => n.selected)) {
        reactFlowStore.setState({ nodesSelectionActive: true });
      }
    });
  };

  // Reactive, not a ref: Shift toggles over a still pointer.
  const [shiftDown, setShiftDown] = useState(false);
  const hoveredEdgeIdRef = useRef<number | null>(null);

  // The edge `node` sits on, if compatible.
  // Reads refs, so identity is stable across drags.
  const findCandidateForNode = useCallback(
    (node: LoomNode) => {
      const rect = nodeRect(node);
      if (!rect) return null;
      return findSpliceCandidate({
        node: node.data,
        rect,
        nodes: visibleNodesRef.current.map((n) => n.data),
        edges: visibleEdgesRef.current,
        getInternalNode,
      });
    },
    [getInternalNode]
  );

  // Splice highlight, throttled on a trailing timer.
  // Drag stop re-tests exactly, so lag is harmless.
  // Splicing is opt in: only while Alt is held.
  const spliceTimerRef = useRef(0);
  const dragNodeRef = useRef<LoomNode | null>(null);
  const dragSpliceRef = useRef(false);
  const handleNodeDrag = useCallback<OnNodeDrag<LoomNode>>(
    (event, node) => {
      dragNodeRef.current = node;
      dragSpliceRef.current = event.altKey;
      if (spliceTimerRef.current) return;
      spliceTimerRef.current = window.setTimeout(() => {
        spliceTimerRef.current = 0;
        const dragged = dragNodeRef.current;
        if (!dragged) return;
        setSpliceCandidateEdge(dragSpliceRef.current ? (findCandidateForNode(dragged)?.edgeId ?? null) : null);
      }, SPLICE_HIT_TEST_INTERVAL_MS);
    },
    [findCandidateForNode, setSpliceCandidateEdge]
  );

  // Alt changes don't fire onNodeDrag while still.
  useEffect(() => {
    const onAltKey = (e: KeyboardEvent) => {
      if (e.key !== "Alt") return;
      const dragged = dragNodeRef.current;
      if (!dragged) return;
      // Stops Windows focusing the window menu on Alt release.
      e.preventDefault();
      const splice = e.type === "keydown";
      if (dragSpliceRef.current === splice) return;
      dragSpliceRef.current = splice;
      setSpliceCandidateEdge(splice ? (findCandidateForNode(dragged)?.edgeId ?? null) : null);
    };
    window.addEventListener("keydown", onAltKey);
    window.addEventListener("keyup", onAltKey);
    return () => {
      window.removeEventListener("keydown", onAltKey);
      window.removeEventListener("keyup", onAltKey);
    };
  }, [findCandidateForNode, setSpliceCandidateEdge]);

  const handleNodeDragStop = useCallback(
    async (node: LoomNode, draggedNodes: LoomNode[], splice: boolean) => {
      window.clearTimeout(spliceTimerRef.current);
      spliceTimerRef.current = 0;
      dragNodeRef.current = null;
      dragSpliceRef.current = false;
      const candidate = splice ? findCandidateForNode(node) : null;
      setSpliceCandidateEdge(null);
      // Guard against an empty or stale draggedNodes.
      const moved = (draggedNodes.length > 0 ? draggedNodes : [node]).map((n) => ({
        nodeId: n.id,
        position: n.position,
      }));
      if (candidate) {
        await trySpliceOntoEdge(Number(node.id), candidate.edgeId, candidate.inPort, candidate.outPort, { moved });
      } else {
        await onNodeDragStop(moved);
      }
    },
    [findCandidateForNode, setSpliceCandidateEdge, onNodeDragStop, trySpliceOntoEdge]
  );

  const handleRfNodeDragStop = useCallback<OnNodeDrag<LoomNode>>(
    (event, node, draggedNodes) => {
      flushMoves();
      void handleNodeDragStop(node, draggedNodes ?? [], event.altKey);
    },
    [handleNodeDragStop, flushMoves]
  );

  // Handlers handed to <ReactFlow>, given a stable identity.
  const handleConnect = useCallback(
    (connection: Connection) => void onConnect(connection, shiftHeldRef.current),
    [onConnect]
  );
  // One onDelete, not onNodesDelete plus onEdgesDelete.
  // Those raced removeNode with extra undo steps.
  // So only explicitly selected surviving wires disconnect here.
  const handleDelete = useCallback(
    async ({ nodes: deletedNodes, edges: deletedEdges }: { nodes: LoomNode[]; edges: LoomEdge[] }) => {
      const deletedNodeIds = new Set(deletedNodes.map((n) => n.id));
      const looseEdges = deletedEdges.filter(
        (e) => !deletedNodeIds.has(e.source) && !deletedNodeIds.has(e.target)
      );
      if (looseEdges.length > 0) await onEdgesDelete(looseEdges);
      if (deletedNodes.length > 0) await onNodesDelete(deletedNodes);
    },
    [onEdgesDelete, onNodesDelete]
  );
  const handleEdgeClick = useCallback(
    (event: React.MouseEvent, edge: LoomEdge) => {
      // Shift+click deletes a wire.
      if (!event.shiftKey) return;
      // A deleted wire never fires mouseleave.
      hoveredEdgeIdRef.current = null;
      setPendingDeleteEdge(null);
      void deleteEdge(Number(edge.id));
    },
    [deleteEdge, setPendingDeleteEdge]
  );
  // Tracks the hovered wire regardless of Shift.
  const handleEdgeMouseEnter = useCallback(
    (_event: React.MouseEvent, edge: LoomEdge) => {
      hoveredEdgeIdRef.current = Number(edge.id);
      if (shiftHeldRef.current) setPendingDeleteEdge(Number(edge.id));
    },
    [setPendingDeleteEdge]
  );
  const handleEdgeMouseLeave = useCallback(() => {
    hoveredEdgeIdRef.current = null;
    if (shiftHeldRef.current) setPendingDeleteEdge(null);
  }, [setPendingDeleteEdge]);
  // Right-click inside a selection acts on all of it.
  // visibleIds keeps other scopes out.
  const selectedVisibleIds = useCallback(
    () =>
      useGraphStore
        .getState()
        .nodes.filter((n) => n.selected && visibleIdsRef.current.has(n.id))
        .map((n) => Number(n.id)),
    []
  );
  const handleNodeContextMenu = useCallback<NodeMouseHandler<LoomNode>>(
    (_event, node) => {
      const ids = selectedVisibleIds();
      const id = Number(node.id);
      setMenuTarget(ids.length >= 2 && ids.includes(id) ? { type: "selection", ids } : { type: "node", id });
    },
    [selectedVisibleIds]
  );
  // The selection box covers nodes, so handle its menu.
  const handleSelectionContextMenu = useCallback(
    (_event: React.MouseEvent, selectedNodes: LoomNode[]) => {
      const ids = selectedNodes.filter((n) => visibleIdsRef.current.has(n.id)).map((n) => Number(n.id));
      if (ids.length >= 2) setMenuTarget({ type: "selection", ids });
      else if (ids.length === 1) setMenuTarget({ type: "node", id: ids[0] });
    },
    []
  );
  const handleEdgeContextMenu = useCallback(
    (_event: React.MouseEvent, edge: LoomEdge) => setMenuTarget({ type: "edge", id: Number(edge.id) }),
    []
  );
  const handlePaneContextMenu = useCallback(
    (event: MouseEvent | React.MouseEvent) =>
      setMenuTarget({
        type: "pane",
        position: screenToFlowPosition({ x: event.clientX, y: event.clientY }),
      }),
    [screenToFlowPosition]
  );

  const handleDrop = useCallback(
    (event: React.DragEvent) => {
      event.preventDefault();
      // Drop the kind-based highlight. The rAF retry re-derives.
      setSpliceCandidateEdge(null);
      const kind = event.dataTransfer.getData(DRAG_MIME_TYPE) as DragKind | "";
      if (!kind) {
        // Take the File now: DataTransfer empties after this handler.
        const midiFile = findDroppedMidiFile(event.dataTransfer);
        if (!midiFile) return;
        const dropPosition = screenToFlowPosition({ x: event.clientX, y: event.clientY });
        void (async () => {
          const path = await stageDroppedMidiFile(midiFile);
          if (!path) {
            useGraphStore.setState({ lastError: `"${midiFile.name}" is not a MIDI file Loom can read.` });
            return;
          }
          await useGraphStore.getState().addPianoRollFromMidi(path, dropPosition);
        })();
        return;
      }
      // Only an Alt drop splices the node onto a wire.
      const splice = event.altKey;
      // Set only by Plugins and Files tab drags.
      const pluginId = event.dataTransfer.getData(DRAG_PLUGIN_ID_MIME_TYPE) || null;
      const samplePath = event.dataTransfer.getData(DRAG_SAMPLE_PATH_MIME_TYPE) || null;
      // Preset drag wins over pluginId and samplePath.
      // It configures the node in one bridge call.
      const presetPath = event.dataTransfer.getData(DRAG_PRESET_PATH_MIME_TYPE) || null;
      // Files tab drags create in one call.
      const midiPath = event.dataTransfer.getData(DRAG_MIDI_PATH_MIME_TYPE) || null;
      const projectItems = event.dataTransfer.getData(DRAG_PROJECT_ITEMS_MIME_TYPE) || null;
      const position = screenToFlowPosition({ x: event.clientX, y: event.clientY });
      void (async () => {
        let newId: number;
        if (projectItems) {
          const { projectPath, ids } = JSON.parse(projectItems) as ProjectDragPayload;
          const newIds = await useGraphStore.getState().importProjectNodes(projectPath, ids, position);
          // Only a lone copy can splice the wire beneath.
          newId = newIds.length === 1 ? newIds[0] : 0;
        } else if (kind === "group") {
          // Empty group drags can't use addNodeAt.
          // A preset path takes priority.
          newId = presetPath
            ? await addGroupFromPreset(presetPath, position)
            : await createEmptyGroup(position);
        } else if (presetPath) {
          newId = await useGraphStore.getState().addNodeFromPreset(presetPath, position);
        } else if (midiPath) {
          newId = await useGraphStore.getState().addPianoRollFromMidi(midiPath, position);
        } else {
          newId = await addNodeAt(kind, position);
          if (newId !== 0) {
            // Fill first, so splicing sees the real ports.
            if (pluginId) await useGraphStore.getState().instantiatePlugin(newId, pluginId, false, true);
            else if (samplePath) await useGraphStore.getState().loadSampleAtPath(newId, samplePath, true);
          }
        }
        if (newId === 0 || !splice) return;

        withMeasuredNode(getInternalNode, String(newId), 0, (internal, width, height) => {
          const rect: Rect = { x: internal.internals.positionAbsolute.x, y: internal.internals.positionAbsolute.y, width, height };
          // Read the store fresh: this closure may be stale.
          const state = useGraphStore.getState();
          const descriptor = state.nodes.find((n) => n.id === String(newId))?.data;
          if (!descriptor) return;

          const candidate = findSpliceCandidate({
            node: descriptor,
            rect,
            nodes: state.nodes.map((n) => n.data),
            edges: state.edges,
            getInternalNode,
          });
          if (candidate) {
            void state.trySpliceOntoEdge(newId, candidate.edgeId, candidate.inPort, candidate.outPort, {
              joinNodeAdd: true,
            });
          }
        });
      })();
    },
    [screenToFlowPosition, addNodeAt, createEmptyGroup, addGroupFromPreset, getInternalNode, setSpliceCandidateEdge]
  );

  // Palette drags have no real node yet.
  // An approximation drives the highlight. Drop re-derives it.
  const handleDragOver = useCallback(
    (event: React.DragEvent) => {
      event.preventDefault();
      // OS drags often allow copy only. "move" blocks drop.
      if (isExternalFileDrag(event.dataTransfer)) {
        event.dataTransfer.dropEffect = "copy";
        setSpliceCandidateEdge(null);
        return;
      }
      event.dataTransfer.dropEffect = "move";

      // Empty Groups have no ports, so no preview.
      if (!draggingKind || draggingKind === "group" || !event.altKey) {
        setSpliceCandidateEdge(null);
        return;
      }

      const flowPosition = screenToFlowPosition({ x: event.clientX, y: event.clientY });
      const rect: Rect = { x: flowPosition.x, y: flowPosition.y, ...PALETTE_PREVIEW_SIZE };
      const candidate = findSpliceCandidate({
        node: paletteKindNode(draggingKind),
        rect,
        nodes: visibleNodes.map((n) => n.data),
        edges: visibleEdges,
        getInternalNode,
      });
      setSpliceCandidateEdge(candidate?.edgeId ?? null);
    },
    [screenToFlowPosition, visibleNodes, visibleEdges, getInternalNode, setSpliceCandidateEdge]
  );

  // dragleave also fires crossing child elements.
  // Clear only when relatedTarget is outside.
  const handleDragLeave = useCallback(
    (event: React.DragEvent) => {
      if (event.currentTarget.contains(event.relatedTarget as Node | null)) return;
      setSpliceCandidateEdge(null);
    },
    [setSpliceCandidateEdge]
  );

  // Held Shift state for hot-swap.
  // Cleared on blur, so it can't stick.
  useEffect(() => {
    function onKeyDown(e: KeyboardEvent) {
      if (e.key === "Shift") {
        shiftHeldRef.current = true;
        setShiftDown(true);
      }
    }
    function onKeyUp(e: KeyboardEvent) {
      if (e.key === "Shift") {
        shiftHeldRef.current = false;
        setShiftDown(false);
      }
    }
    function onBlur() {
      shiftHeldRef.current = false;
      setShiftDown(false);
    }

    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("keyup", onKeyUp);
    window.addEventListener("blur", onBlur);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("keyup", onKeyUp);
      window.removeEventListener("blur", onBlur);
    };
  }, []);

  // Recompute on hover or Shift change.
  // The input-port half lives in PortRow.
  useEffect(() => {
    setPendingDeleteEdge(shiftDown ? hoveredEdgeIdRef.current : null);
  }, [shiftDown, setPendingDeleteEdge]);

  // All keybindings live here. No hotkey library is used.
  useEffect(() => {
    // Read at keypress time, avoiding re-binds.
    const selectedVisibleIds = () =>
      useGraphStore
        .getState()
        .nodes.filter((n) => n.selected && visibleIdsRef.current.has(n.id))
        .map((n) => Number(n.id));

    function onKeyDown(e: KeyboardEvent) {
      // Overview events must never hit these shortcuts.
      // They would edit the main graph.
      if ((e.target as HTMLElement | null)?.closest?.(".overview-panel")) return;

      if (e.key === "Escape") {
        deselectAll();
        setMenuTarget(null);
        return;
      }

      // Tab toggles the palette, except typing or dialogs.
      if (
        e.key === "Tab" &&
        !e.ctrlKey &&
        !e.altKey &&
        !e.metaKey &&
        !e.shiftKey &&
        !isTextEntry(document.activeElement) &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        // Ignore key auto-repeat.
        if (!e.repeat) togglePalette();
        return;
      }

      // In dialogs, Space belongs to the focused control.
      if (
        e.key === " " &&
        !isTextEntry(document.activeElement) &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        if (e.repeat) return;
        // Ctrl+Space pauses. Plain Space is Play/Stop.
        if (e.ctrlKey || e.metaKey) void useGraphStore.getState().togglePause();
        else void (isPlaying ? stop() : play());
        return;
      }

      // R toggles automation Record.
      if (
        e.key.toLowerCase() === "r" &&
        !e.ctrlKey &&
        !e.altKey &&
        !e.metaKey &&
        !e.shiftKey &&
        !isTextEntry(document.activeElement) &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        if (!e.repeat) void useGraphStore.getState().toggleRecord();
        return;
      }

      if (!(e.ctrlKey || e.metaKey) || isTextEntry(document.activeElement)) return;
      if (document.querySelector(".panel-dialog__overlay")) return;
      const key = e.key.toLowerCase();

      if (key === "z" && !e.shiftKey) {
        e.preventDefault();
        void undo();
      } else if ((key === "z" && e.shiftKey) || key === "y") {
        e.preventDefault();
        void redo();
      } else if (key === "d") {
        e.preventDefault();
        // Scoped to visibleIds, so hidden selections don't copy.
        const selectedIds = selectedVisibleIds();
        if (selectedIds.length > 0) void duplicateNodes(selectedIds, { x: 24, y: 24 });
      } else if (key === "c") {
        e.preventDefault();
        copySelection();
      } else if (key === "v") {
        e.preventDefault();
        void pasteClipboard();
      } else if (key === "a") {
        e.preventDefault();
        selectAll();
      } else if (key === "x") {
        const selected = useGraphStore.getState().nodes.filter((n) => n.selected);
        if (selected.length === 1) {
          e.preventDefault();
          void dissolveNode(Number(selected[0].id));
        }
      } else if (key === "r" && !e.shiftKey) {
        // Rename the one selected node.
        e.preventDefault();
        const selectedIds = selectedVisibleIds();
        if (selectedIds.length === 1) useGraphStore.getState().requestNodeRename(selectedIds[0]);
      } else if (key === "g") {
        e.preventDefault();
        // Scoped to visibleIds.
        const selectedIds = selectedVisibleIds();
        if (selectedIds.length >= 2) void groupSelection(selectedIds);
      }
    }

    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [
    undo,
    redo,
    duplicateNodes,
    copySelection,
    pasteClipboard,
    selectAll,
    deselectAll,
    dissolveNode,
    groupSelection,
    togglePalette,
    isPlaying,
    play,
    stop,
  ]);

  // Reveal-in-graph viewport move.
  // The store already set scope and selection.
  // setCenter is only reachable from this ReactFlowProvider.
  useEffect(() => {
    if (pendingRevealNodeId === null) return;
    const target = useGraphStore.getState().nodes.find((n) => n.id === String(pendingRevealNodeId));
    consumePendingReveal();
    if (!target) return;
    const { width, height } = target.measured ?? {};
    const cx = target.position.x + (width ?? 0) / 2;
    const cy = target.position.y + (height ?? 0) / 2;
    void setCenter(cx, cy, { zoom: 1.2, duration: 500 });
  }, [pendingRevealNodeId, consumePendingReveal, setCenter]);

  // Palette double-click adds at canvas centre.
  // Only here can the position be computed.
  useEffect(() => {
    if (!pendingCenterAdd) return;
    const request = consumePendingCenterAdd();
    if (!request) return;
    const canvasEl = canvasDivRef.current;
    if (!canvasEl) return;
    const bounds = canvasEl.getBoundingClientRect();
    const center = screenToFlowPosition({ x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2 });
    const nodeIds = visibleNodesRef.current.map((n) => n.id);
    const position = findClearCenterPosition(center, visibleEdges, nodeIds, getInternalNode);
    void (async () => {
      const newId =
        request.kind === "group" ? await createEmptyGroup(position) : await addNodeAt(request.kind, position);
      if (newId !== 0 && request.pluginId) {
        await useGraphStore.getState().instantiatePlugin(newId, request.pluginId, false, true);
      }
    })();
  }, [
    pendingCenterAdd,
    consumePendingCenterAdd,
    screenToFlowPosition,
    visibleEdges,
    getInternalNode,
    addNodeAt,
    createEmptyGroup,
  ]);

  return (
    <ContextMenu.Root onOpenChange={(open) => !open && setMenuTarget(null)}>
      <ContextMenu.Trigger asChild>
        <div
          ref={canvasDivRef}
          className="canvas"
          onDrop={handleDrop}
          onDragOver={handleDragOver}
          onDragLeave={handleDragLeave}
          onPointerDownCapture={handlePortPointerDownCapture}
          onPointerUpCapture={disarmAdditiveBoxSelect}
          onPointerCancelCapture={disarmAdditiveBoxSelect}
          onMouseDownCapture={handlePortMouseEventCapture}
          onClickCapture={handlePortMouseEventCapture}
        >
          <LiveOverlayProvider name="canvas">
          <ReactFlow<LoomNode, LoomEdge>
            nodes={visibleNodes}
            edges={visibleEdges}
            nodeTypes={nodeTypes}
            edgeTypes={edgeTypes}
            onNodesChange={handleNodesChange}
            onEdgesChange={handleEdgesChange}
            onSelectionEnd={handleSelectionEnd}
            onConnect={handleConnect}
            onConnectEnd={handleConnectEnd}
            onMoveStart={handleMoveStart}
            onMoveEnd={handleMoveEnd}
            isValidConnection={isValidConnection}
            // Smaller than the default 20px.
            // Adjacent handles otherwise snap by accident.
            connectionRadius={10}
            // Splice: drag lights the wire, drag stop commits.
            onNodeDrag={handleNodeDrag}
            onNodeDragStop={handleRfNodeDragStop}
            onDelete={handleDelete}
            onEdgeClick={handleEdgeClick}
            onEdgeMouseEnter={handleEdgeMouseEnter}
            onEdgeMouseLeave={handleEdgeMouseLeave}
            onNodeContextMenu={handleNodeContextMenu}
            onSelectionContextMenu={handleSelectionContextMenu}
            onEdgeContextMenu={handleEdgeContextMenu}
            onPaneContextMenu={handlePaneContextMenu}
            deleteKeyCode={DELETE_KEY_CODES}
            onBeforeDelete={handleBeforeDelete}
            // Ctrl+drag marquee. Shift is already taken by wires.
            selectionKeyCode="Control"
            colorMode="dark"
            minZoom={0.1}
            fitView
            fitViewOptions={FIT_VIEW_OPTIONS}
            snapToGrid={snapToGridEnabled}
            snapGrid={SNAP_GRID}
            proOptions={PRO_OPTIONS}
          >
            {SIGNAL_FIELD_ELEMENT}
            {BACKGROUND_ELEMENT}
            {/* Wire level glow, under the nodes. */}
            {LIVE_WIRES_ELEMENT}
            {/* Tick-rate node visuals, above the node layer. */}
            {LIVE_OVERLAY_ELEMENT}
            {LIVE_VISIBILITY_ELEMENT}
            {/* Ctrl+hover preview cable, drawn via ViewportPortal. */}
            <PortConnectPreview nodes={visibleNodes} edges={visibleEdges} />
            {/* Controls plus the minimap its last button toggles. */}
            {CONTROLS_ELEMENT}
            {/* Above the minimap. Off unless "Debug info". */}
            {DEBUG_OVERLAY_ELEMENT}
            {BREADCRUMB_ELEMENT}
          </ReactFlow>
          </LiveOverlayProvider>
        </div>
      </ContextMenu.Trigger>
      {menuTarget?.type === "node" && <CanvasMenus.NodeMenuContent nodeId={menuTarget.id} />}
      {menuTarget?.type === "selection" && <CanvasMenus.SelectionMenuContent nodeIds={menuTarget.ids} />}
      {menuTarget?.type === "edge" && <CanvasMenus.EdgeMenuContent edgeId={menuTarget.id} />}
      {menuTarget?.type === "pane" && (
        <CanvasMenus.PaneMenuContent position={menuTarget.position} onAddNode={(kind, pos) => void addNodeAt(kind, pos)} />
      )}
      {menuTarget?.type === "connect-void" && (
        <CanvasMenus.ConnectDropMenuContent
          kinds={menuTarget.compatibleKinds}
          onAddNode={(kind) => void handleConnectVoidAddNode(kind, menuTarget)}
        />
      )}
    </ContextMenu.Root>
  );
}
