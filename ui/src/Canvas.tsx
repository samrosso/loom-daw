/**
 * The node canvas — §6.2, M2. Renders the store's nodes/edges, and turns
 * user gestures (drag-from-palette, connect, delete, drag-to-move,
 * undo/redo shortcuts) into store actions. The store owns the actual
 * bridge calls and refresh-after-mutate cycle; this component only
 * translates React Flow events into store method calls.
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
import { freezeLocksEdge, isFrozen } from "@/lib/freezeLock";
import { DeviceNode } from "@/nodes/DeviceNode";
import { PluginDeviceNode } from "@/nodes/PluginDeviceNode";
import { PianoRollNode } from "@/nodes/PianoRollNode";
import { AudioLoopNode } from "@/nodes/AudioLoopNode";
import { SequencerNode } from "@/nodes/SequencerNode";
import { SamplerNode } from "@/nodes/SamplerNode";
import { DrumKitNode } from "@/nodes/DrumKitNode";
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
import * as ContextMenu from "@/ContextMenu";
import { findSpliceCandidate, rectIntersectsAnyEdge, type Rect } from "@/lib/edgeSplice";
import { findDroppedMidiFile, isExternalFileDrag, stageDroppedMidiFile } from "@/lib/externalMidiDrop";
import { findNearestCompatiblePort, readHandleElement } from "@/lib/nearestPort";
import { PALETTE_KINDS, type NodeDescriptor, type PaletteNodeKind, type PortKind } from "@/types";

const panAnimationEnabled = () => perfFlags.panAnimation;

type MenuTarget =
  | { type: "node"; id: number }
  // Two or more nodes, opened from the selection box or from a node that
  // belongs to the selection. ids are already scoped to visibleIds.
  | { type: "selection"; ids: number[] }
  | { type: "edge"; id: number }
  | { type: "pane"; position: { x: number; y: number } }
  // Ctrl-drag a cable and drop it in the void: pick a compatible node kind
  // from a context menu, and it's placed at the drop point and auto-wired
  // to the handle the drag started from. fromHandleType/portKind are the
  // dragged handle's own direction/kind (see findPortKind below) —
  // compatibleKinds is PALETTE_KIND_PORTS pre-filtered to the kinds that
  // actually offer a matching port, computed once at drop time so the menu
  // never has to repeat that lookup per item.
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

// Shared by isValidConnection and the Ctrl-drag-to-void handler below — both
// need "what kind is the port at this node/handle/direction", the same
// (id, direction) keying GraphModel::findPort (backend) uses, since a Group
// node's mirrored boundary ports reuse the same id on both sides (see
// isValidConnection's own comment).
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

// Ctrl/Cmd-driven shortcuts below should get out of the way of normal text
// editing (e.g. Ctrl+A/Ctrl+C inside the tempo field) — same narrower-scope
// precedent TempoField's own onKeyDown already keeps to.
function isTypingInInput(): boolean {
  const el = document.activeElement;
  return el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement;
}

// "Drop node on wire" splicing — a node's current on-canvas bounding rect,
// or null if React Flow hasn't measured it yet (e.g. the first animation
// frame after it's created — see handleDrop below).
function nodeRect(node: LoomNode): Rect | null {
  const { width, height } = node.measured ?? {};
  if (width == null || height == null) return null;
  return { x: node.position.x, y: node.position.y, width, height };
}

// "Drop node on wire" splicing's live highlight while dragging a *fresh*
// node in from the palette (as opposed to an already-placed one — see
// findCandidateForNode below): the real node doesn't exist server-side yet,
// so there's no real NodeDescriptor to hit-test with until after it's
// dropped. This is a frontend-only approximation of what
// ProjectController::buildDescriptor would give each palette kind, just
// enough of it (which port kinds it has, in which direction) for
// findSpliceCandidate's port-matching — never sent to the backend, and never
// what actually decides whether a splice happens (handleDrop below always
// re-derives that from the real, backend-created node). Worst case a stale
// entry here ever costs is a live highlight that doesn't quite match what
// dropping would do — not an incorrect splice.
const PALETTE_KIND_PORTS: Record<PaletteNodeKind, { in: PortKind[]; out: PortKind[] }> = {
  gain: { in: ["audio"], out: ["audio"] },
  pan: { in: ["audio"], out: ["audio"] },
  mixer: { in: ["audio"], out: ["audio"] },
  output: { in: ["audio"], out: [] },
  pianoroll: { in: [], out: ["midi"] },
  // Now has one real MIDI input too (Trigger) - same "one dedicated MIDI
  // in-port, no other primary input" shape lfo/envelope/curveLfo already
  // have below, not midiSwitch/audioSwitch's "other primary inputs plus a
  // separate excluded Trigger In" shape.
  sequencer: { in: ["midi"], out: ["midi"] },
  // A hardware MIDI controller source — no inputs of any kind, one MIDI Out.
  pianoInput: { in: [], out: ["midi"] },
  // A hardware MIDI destination: one MIDI In, no outputs.
  midiOutput: { in: ["midi"], out: [] },
  // The audio device's input channels: no inputs, one stereo Audio Out.
  hardwareInput: { in: [], out: ["audio"] },
  // Spawns with no ports at all until a plugin is actually picked — same as
  // the real node's own NodeDescriptor (ProjectController::buildDescriptor
  // never gives NodeKind::PluginInstance any ports; PluginDeviceNode.tsx's
  // picker fills them in later), so "never splices while still empty" is
  // consistent with the real backend behavior, not a preview-only quirk.
  plugin: { in: [], out: [] },
  sampler: { in: ["midi"], out: ["audio"] },
  drumKit: { in: ["midi"], out: ["audio"] },
  drumPattern: { in: ["midi"], out: ["midi"] },
  // Audio Out, plus the Env and Gate Control outs.
  oscillator: { in: ["midi", "audio"], out: ["audio", "control"] },
  filter: { in: ["audio"], out: ["audio"] },
  compressor: { in: ["audio"], out: ["audio"] },
  limiter: { in: ["audio"], out: ["audio"] },
  // A new tunnel starts on Audio (a new Tunnel Out takes its channel's
  // kind, which is only known once it exists).
  tunnelIn: { in: ["audio"], out: [] },
  tunnelOut: { in: [], out: ["audio"] },
  // Sidechain is a second audio in, same as compressor's: not listed.
  gate: { in: ["audio"], out: ["audio"] },
  // Carrier In splices onto the cable; Modulator is a second audio in, not listed.
  vocoder: { in: ["audio"], out: ["audio"] },
  pitchTracker: { in: ["audio"], out: ["midi"] },
  parametricEq: { in: ["audio"], out: ["audio"] },
  // Key In is a second audio in, same as compressor's Sidechain.
  saturation: { in: ["audio"], out: ["audio"] },
  chorus: { in: ["audio"], out: ["audio"] },
  phaser: { in: ["audio"], out: ["audio"] },
  flanger: { in: ["audio"], out: ["audio"] },
  pitchShifter: { in: ["audio"], out: ["audio"] },
  reverb: { in: ["audio"], out: ["audio"] },
  stereoutility: { in: ["audio"], out: ["audio"] },
  meter: { in: ["audio"], out: ["audio"] },
  lfo: { in: ["midi"], out: ["control"] },
  // Same Control Mod Out + MIDI Retrigger In shape as lfo above.
  envelope: { in: ["midi"], out: ["control"] },
  curveLfo: { in: ["midi"], out: ["control"] },
  // Audio in, smoothed level out as Control. No audio out.
  envelopeFollower: { in: ["audio"], out: ["control"] },
  // MIDI in, five Control outs.
  midiToControl: { in: ["midi"], out: ["control"] },
  // Preview-only shape — the real node spawns with 2 self-growing inputs
  // (ProjectController::buildDescriptor), matching Mixer's own "always
  // splices as multi-in single-out" precedent.
  midiSwitch: { in: ["midi"], out: ["midi"] },
  // Same preview-only-reflects-spawn-time-shape precedent as midiSwitch
  // above — the real node spawns with 2 self-growing Audio-In ports (plus
  // a fixed Trigger In not represented in this drag-preview shape).
  audioSwitch: { in: ["audio"], out: ["audio"] },
  modSwitch: { in: ["control"], out: ["control"] },
  // Same Control Mod Out + MIDI Retrigger In shape as lfo above.
  noiseModulator: { in: ["midi"], out: ["control"] },
  scaleFit: { in: ["midi"], out: ["midi"] },
  arpeggiator: { in: ["midi"], out: ["midi"] },
  // Shifts note pitch by a fixed number of semitones — see
  // MidiTransposeProcessor.h.
  midiTranspose: { in: ["midi"], out: ["midi"] },
  // Reshapes Note On velocity, see MidiVelocityProcessor.h.
  midiVelocity: { in: ["midi"], out: ["midi"] },
  // Clock pulse generator with a Reset input, see MidiClockProcessor.h.
  midiClock: { in: ["midi"], out: ["midi"] },
  // Spawns with two MIDI Outs, grown on the node itself.
  midiSplitter: { in: ["midi"], out: ["midi"] },
  delay: { in: ["audio"], out: ["audio"] },
  // No inputs of any kind, and a preview-only single Control Out — the real
  // node spawns with exactly one knob and grows to 16 (see
  // MacroProcessor.h). Having no inputs means it can never be spliced INTO
  // an existing cable, which findSpliceCandidate already handles for any
  // node whose `in` list is empty (pianoroll sets the same precedent).
  macro: { in: [], out: ["control"] },
  // 2..8 Control In inputs combined into one Control Out - see MathProcessor.h.
  math: { in: ["control"], out: ["control"] },
  granular: { in: ["midi", "audio"], out: ["audio"] },
  // No inputs of any kind, same reasoning as macro just above — the real
  // node spawns with exactly one button and grows to 16 (see
  // ButtonMacroButtonProcessor.h), each with its own Control Out AND Midi
  // Out (both listed as `out`, unlike macro's Control-only shape).
  buttonMacro: { in: [], out: ["control", "midi"] },
  // Three independent stereo outs (Low/Mid/High), each its own bus — see
  // ProjectController::buildDescriptor's NodeKind::BandSplitter case.
  bandsplitter: { in: ["audio"], out: ["audio", "audio", "audio"] },
  // Two mono outs (Left/Right) - see ProjectController::buildDescriptor's
  // NodeKind::StereoSplitter case.
  stereosplitter: { in: ["audio"], out: ["audio", "audio"] },
  // Two mono ins (Left/Right) - the mirror image of stereosplitter above.
  stereomerger: { in: ["audio", "audio"], out: ["audio"] },
  // Two stereo Audio Ins -> one stereo Audio Out - an equal-power
  // crossfader with one Balance knob; see FadeProcessor.h.
  fade: { in: ["audio", "audio"], out: ["audio"] },
  // Stereo Audio In -> Audio Out passthrough, same shape as gain/pan -
  // see Source/Nodes/RecorderProcessor.h.
  recorder: { in: ["audio"], out: ["audio"] },
  // MIDI In -> MIDI Out passthrough, same shape as scaleFit/midiTranspose -
  // see Source/Nodes/MidiRecorderProcessor.h.
  midiRecorder: { in: ["midi"], out: ["midi"] },
  // Stereo Audio In + a Midi (Trigger In) input, stereo Audio Out - see
  // Source/Nodes/ResamplerProcessor.h. Both `in` entries are real (unlike
  // midiSwitch/audioSwitch's Trigger In, this node has no OTHER primary
  // input to prioritize over it in this preview-only shape).
  resampler: { in: ["audio", "midi"], out: ["audio"] },
  looper: { in: ["audio", "midi"], out: ["audio"] },
  // MIDI In (ignored in Global trigger mode) + master Audio Out + the one
  // starting Track 1 Out (AudioLoopProcessor's own constructor) - more grow
  // live via addAudioLoopTrack, same "preview only reflects the spawn-time
  // shape" precedent bandsplitter/midiSwitch above already set.
  audioLoop: { in: ["midi"], out: ["audio", "audio"] },
  // Zero ports of any kind (GraphTypes.h's NodeKind::Note has none, ever).
  // A portless entry here means findSpliceCandidate never treats a Note as
  // a splice candidate while dragging one in, the same correct-by-
  // construction behavior plugin's own empty entry above already gets, not
  // a special case written for Note.
  note: { in: [], out: [] },
};

// DeviceNode.tsx is a fixed w-48 (192px); height varies with param count.
// Only used for the live-drag preview's hit-test rect — the actual splice at
// drop time measures the real, just-created node instead (see handleDrop).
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

// "Drop node on wire" splicing at drop time (handleDrop below) needs the
// freshly-created node's real measured size, which React Flow only knows a
// frame or more after the node first mounts. Retries a handful of rAF ticks
// rather than the single one this used to give up after — on a slower
// paint/layout pass one frame isn't always enough, and silently skipping the
// splice (the node still gets placed normally either way) is a worse
// failure mode than a few extra rAF ticks' latency.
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

// Palette double-click ("pop at the center of canvas, no cable
// intersection" — see store.ts's pendingCenterAdd effect below). Starts at
// the requested center and, if a PALETTE_PREVIEW_SIZE-sized rect there
// would cross an existing edge, walks outward ring by ring (8+ evenly
// spaced points per ring, more as the ring grows) until it finds a clear
// spot. Falls back to dead center if the canvas is too wire-dense to find
// one within CENTER_ADD_MAX_RADIUS — better to land on a cable once than to
// never place the node at all.
const CENTER_ADD_RING_STEP = 48;
const CENTER_ADD_MAX_RADIUS = 720;

function findClearCenterPosition(
  center: { x: number; y: number },
  edges: LoomEdge[],
  getInternalNode: (id: string) => InternalNode | undefined
): { x: number; y: number } {
  const { width, height } = PALETTE_PREVIEW_SIZE;
  const topLeftOf = (cx: number, cy: number) => ({ x: cx - width / 2, y: cy - height / 2 });
  const rectAt = (cx: number, cy: number): Rect => ({ ...topLeftOf(cx, cy), width, height });

  if (!rectIntersectsAnyEdge(rectAt(center.x, center.y), edges, getInternalNode)) {
    return topLeftOf(center.x, center.y);
  }

  for (let radius = CENTER_ADD_RING_STEP; radius <= CENTER_ADD_MAX_RADIUS; radius += CENTER_ADD_RING_STEP) {
    const directions = Math.max(8, Math.round((2 * Math.PI * radius) / CENTER_ADD_RING_STEP));
    for (let i = 0; i < directions; i++) {
      const angle = (i / directions) * 2 * Math.PI;
      const cx = center.x + Math.cos(angle) * radius;
      const cy = center.y + Math.sin(angle) * radius;
      if (!rectIntersectsAnyEdge(rectAt(cx, cy), edges, getInternalNode)) return topLeftOf(cx, cy);
    }
  }

  return topLeftOf(center.x, center.y);
}

// Exported for OverviewCanvas.tsx, which wraps every entry in
// OverviewContext.Provider (see that file's own overviewNodeTypes) so a
// node renderer can suppress topology-changing controls while rendered
// inside the Overview panel — see the removed spec 2026-08-28-overview-panel-design (git history)'s "The Overview context" section.
// React Flow hands every node renderer its absolute position, so a dragged
// node's whole body re-rendered on each frame of the drag: about 4000 fibers
// a second for a Sequencer, every knob and context menu included. No renderer
// reads the position, so the memo comparison leaves it out.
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

// The per-wire volume/MIDI-activity visualizer — see LevelEdge.tsx. store.ts's
// toFlowEdge sets every edge's `type` to "level", so this is the only edge
// renderer in the app.
const edgeTypes = {
  level: LevelEdge,
};

// Node grouping: "Root / Group A / Group B" — the current groupViewStack
// resolved to display names, each crumb navigating back to that depth.
// Reads the FULL node list (not the scoped visibleNodes below), since by
// definition every ancestor named here is NOT in the currently-visible
// scope — it's the container the user is standing inside of.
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

// Static <ReactFlow> props and children, hoisted so their identity survives
// Canvas re-rendering on every drag tick. React Flow's StoreUpdater writes
// each prop whose identity changed into its store and wakes every subscriber,
// and a child element created inline is re-rendered even with unchanged props.
// Bare "x" only: React Flow matches the exact pressed-key set, so Ctrl+X
// (dissolve, handled below) never triggers a delete.
const DELETE_KEY_CODES = ["Backspace", "Delete", "x"];
const FIT_VIEW_OPTIONS = { padding: 0.75 };
// Hides React Flow's corner attribution link.
const PRO_OPTIONS = { hideAttribution: true };
const SNAP_GRID: [number, number] = [CANVAS_GRID_SIZE, CANVAS_GRID_SIZE];
// Dots only: the opaque Signal Field canvas under it paints the neutral-950 fill.
// React Flow gives the background z-index -1, which would put it under that
// canvas, so it is lifted to 0 and listed after the canvas to paint above it.
const BACKGROUND_STYLE = { zIndex: 0 };
// Own component so the Settings > Visual grid toggle re-renders only this.
function CanvasGridDots() {
  const visible = useGraphStore((s) => s.canvasGridVisible);
  if (!visible) return null;
  return <Background gap={CANVAS_GRID_SIZE} color={tokenColor("neutral-700")} bgColor="transparent" style={BACKGROUND_STYLE} />;
}
const BACKGROUND_ELEMENT = <CanvasGridDots />;
const SIGNAL_FIELD_ELEMENT = <SignalField />;
const LIVE_WIRES_ELEMENT = <LiveWiresCanvas />;
const LIVE_OVERLAY_ELEMENT = <LiveOverlayCanvas />;
// Reports the visible nodes and wires to the backend, which stops sending
// readouts for the rest (live/visibility.ts). Renders nothing.
const LIVE_VISIBILITY_ELEMENT = <LiveVisibility />;
// Own component so a minimap toggle re-renders only the controls and the
// minimap, not the whole canvas.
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

// How often the splice hit test may run while a node is dragged. It measures
// every wire (getBBox), which forces a synchronous layout, so it runs on a
// trailing timer instead of inside each drag event.
const SPLICE_HIT_TEST_INTERVAL_MS = 100;

// Returns `prev` when `next` holds the same elements in the same order, so a
// derived array keeps its identity across renders that did not change it.
function keepIfSame<T>(prev: T[], next: T[]): T[] {
  if (prev.length !== next.length) return next;
  for (let i = 0; i < next.length; i++) if (prev[i] !== next[i]) return next;
  return prev;
}

// Additive box select (see Canvas's boxSelectBaseRef): turns a deselect of
// anything selected before the drag back into a select.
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

  // Node grouping: which nodes/edges the canvas currently shows — a node is
  // visible when its parentGroupId matches the current scope (0/root when
  // groupViewStack is empty). Cheap, plain filters over the raw store
  // arrays — deliberately unmemoized, per this codebase's own convention of
  // reaching for useMemo only when a derivation is actually expensive (this
  // one isn't; see docs/agents/conventions.md). An edge that crosses a
  // group boundary already names the real Group node (or a real member) as
  // its endpoint on each side — see GraphTypes.h's NodeKind::Group comment
  // — so it's either fully inside the current scope or fully outside it,
  // with nothing in between to reconstruct: no boundary-handle synthesis or
  // ancestor-chain walk needed here, unlike an earlier design of this
  // feature that derived boundary ports from ambient wire crossings.
  const scopeId = groupViewStack.length > 0 ? groupViewStack[groupViewStack.length - 1] : 0;
  const visibleNodes = nodes.filter((n) => (n.data.parentGroupId || 0) === scopeId);
  const visibleIds = new Set(visibleNodes.map((n) => n.id));
  // Edges do not change on a node drag, but visibleNodes does, so the edge
  // list is rebuilt every tick; keep the previous array when nothing in it
  // changed so React Flow is not handed a new edges prop per drag event.
  const visibleEdgesRef = useRef<LoomEdge[]>([]);
  const visibleEdges = keepIfSame(
    visibleEdgesRef.current,
    edges.filter((e) => visibleIds.has(e.source) && visibleIds.has(e.target))
  );
  visibleEdgesRef.current = visibleEdges;
  // Latest render's scope, for handlers that must not re-bind per drag tick.
  const visibleNodesRef = useRef(visibleNodes);
  visibleNodesRef.current = visibleNodes;
  const visibleIdsRef = useRef(visibleIds);
  visibleIdsRef.current = visibleIds;

  // Hot-swap connect (Shift-drag onto an occupied input replaces its wire
  // instead of adding a second one — store.ts's `onConnect` hotSwap param)
  // needs to know whether Shift is held at drop time, but React Flow's
  // onConnect callback only gets the resulting Connection, not the
  // originating pointer event. Tracked independently via a ref (not state —
  // nothing should re-render off this) rather than reading it off the drop
  // event directly, since there is no drop event to read it off of here.
  const shiftHeldRef = useRef(false);

  // Ctrl-drag-to-void menu (handleConnectEnd) — the canvas div itself
  // (ContextMenu.Root's Trigger child), so a synthetic 'contextmenu' event
  // can be dispatched on it directly. See handleConnectEnd's own comment.
  const canvasDivRef = useRef<HTMLDivElement>(null);
  useFitClip(canvasDivRef);
  // Pans and zooms run on the compositor; see compositedViewport.ts.
  const { onMoveStart: handleMoveStart, onMoveEnd: handleMoveEnd } = useCompositedViewport(
    canvasDivRef,
    panAnimationEnabled,
  );

  const { screenToFlowPosition, getInternalNode, setCenter, getViewport, setViewport, fitView } =
    useReactFlow<LoomNode, LoomEdge>();

  // Per-scope camera memory: leaving a scope (entering a group, or exiting
  // back up the breadcrumb) stores its viewport, and returning restores it.
  // A scope never visited this session gets a fitView instead. Session-only
  // and keyed by group id; a reveal-in-graph scope change skips the restore
  // so its own setCenter below decides where the camera lands. Declared
  // before that reveal effect so it runs first in the same commit.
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
    // Wait a frame so the new scope's nodes are measured before fitting.
    const raf = requestAnimationFrame(() => void fitView(FIT_VIEW_OPTIONS));
    return () => cancelAnimationFrame(raf);
  }, [scopeId, getViewport, setViewport, fitView]);

  // ShotDirector.tsx (scripts/shots.ps1) frames one node at a time.
  useEffect(() => {
    const onFit = (e: Event) => void fitView({ ...FIT_VIEW_OPTIONS, ...(e as CustomEvent<object>).detail });
    window.addEventListener("loom:fit-view", onFit);
    return () => window.removeEventListener("loom:fit-view", onFit);
  }, [fitView]);

  // Client-side port-kind compatibility gate. GraphModel::connect's own
  // portKindsCompatible (GraphTypes.h) already rejects a cross-kind
  // connection server-side, but until now nothing told React Flow that on
  // this end — its default handle-proximity snapping has no concept of port
  // kind at all, so during a drag it would happily highlight/snap onto the
  // nearest handle within connectionRadius regardless of kind, only for the
  // drop to then silently fail server-side. That read as two symptoms of
  // the same gap: a wire looking "attracted" to a wrong-kind input while
  // dragging, and a same-kind connection appearing to "refuse" to connect
  // (the drag had actually snapped onto a different, wrong-kind neighbor
  // the user didn't intend). Mirroring the backend's own same-kind-only
  // rule here lets React Flow refuse to snap onto/highlight an incompatible
  // handle in the first place — connection direction (source vs target) is
  // already enforced independently by React Flow's own default "strict"
  // connectionMode, which only ever offers a source-typed handle as a drag
  // origin and a target-typed handle as a drop target, so only port kind
  // needs checking here.
  const isValidConnection = useCallback(
    (connection: Connection | LoomEdge) => {
      const { source, sourceHandle, target, targetHandle } = connection;
      if (source == null || target == null || sourceHandle == null || targetHandle == null) return false;
      // Must also filter by direction, not just id: a Group node's mirrored
      // boundary ports reuse the SAME id on both sides (GroupInput's and
      // GroupOutput's port-id counters are independent — see
      // ProjectController::addGroupPortToTree), so an id-only lookup can
      // resolve to the wrong port's kind and spuriously reject a valid
      // same-kind drag. GraphModel::findPort (backend) already keys on
      // (id, direction) for the same reason.
      const { nodes } = useGraphStore.getState();
      const byId = (id: string) => nodes.find((n) => n.id === id)?.data;
      if (freezeLocksEdge(byId(source), byId(target))) return false;   // a frozen set refuses it
      const sourceKind = findPortKind(nodes, source, sourceHandle, "out");
      const targetKind = findPortKind(nodes, target, targetHandle, "in");
      return sourceKind !== undefined && sourceKind === targetKind;
    },
    []
  );

  // Subgraph freeze: React Flow removes what Delete selects from local state
  // before the bridge answers, so a frozen node or a locked wire is held back
  // here. A wire going with a node being deleted stays in the list: the
  // backend drops it with its node.
  const handleBeforeDelete = useCallback(
    async ({ nodes: toDelete, edges: toDeleteEdges }: { nodes: LoomNode[]; edges: LoomEdge[] }) => {
      const nodes = toDelete.filter((n) => !isFrozen(n.data));
      const goingIds = new Set(nodes.map((n) => n.id));
      const all = useGraphStore.getState().nodes;
      const byId = (id: string) => all.find((n) => n.id === id)?.data;
      // React Flow lists a deleted node's wires too, so a held-back node's
      // wire stays unless it was itself selected and is not locked.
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

  // Ctrl-drag a cable and drop it in the void: opens a context menu of every
  // palette kind with a port compatible with the handle the drag started
  // from, auto-placing and auto-wiring whichever one is picked (see
  // ConnectDropMenuContent/handleConnectVoidAddNode below). Fires on every
  // connection-drag end regardless of outcome — the early returns below bail
  // out for a completed connection (toHandle set), a plain drop with no
  // Ctrl held, or a from-handle React Flow itself failed to resolve.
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

      // Dragging from an output wants the new node's INPUT to match, and
      // vice versa — the direction the new node needs to complete the wire,
      // not the direction of the handle that was dragged.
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
      // Radix's ContextMenu only opens off a real 'contextmenu' event
      // reaching its Trigger (see ContextMenu.tsx's own top comment) —
      // there's no imperative "open at this point" API, so a synthetic one
      // dispatched at the drop coordinates on the canvas div (an ancestor of
      // React Flow's own Pane, so this can never also re-trigger
      // onPaneContextMenu below) opens the SAME menu surface the
      // pane/node/edge menus already share, positioned exactly where the
      // drag was released.
      canvasDivRef.current?.dispatchEvent(
        new MouseEvent("contextmenu", { bubbles: true, cancelable: true, clientX, clientY })
      );
    },
    [screenToFlowPosition]
  );

  // Ctrl-drag-to-void menu selection: places `kind` at the drop point, then
  // wires its first port matching the dragged handle's own kind/direction to
  // that handle. Silently no-ops if the new node ends up without a matching
  // port — shouldn't happen given compatibleKinds was pre-filtered for this,
  // but a real NodeDescriptor is the only source of truth for a dynamically-
  // shaped node's actual starting ports (see PALETTE_KIND_PORTS's own
  // "preview-only" comments), not the preview map that built that filter.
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

  // Ctrl+click a port to wire it straight to the nearest compatible one,
  // with no drag at all — the gray preview cable PortConnectPreview draws
  // on Ctrl+hover shows exactly which port that is before you commit.
  //
  // Intercepted in the CAPTURE phase on the canvas div rather than as an
  // onClick on each <Handle>, for three reasons: handles are rendered in
  // ~15 separate node files, so a per-Handle prop would have to be threaded
  // through all of them; React Flow's own connectOnClick (on by default)
  // already binds the handle's onClick to start a click-connect; and its
  // onMouseDown starts a real connection drag as soon as the pointer moves
  // 1px (connectionDragThreshold's default), which a click with a little
  // hand jitter easily crosses — that drag would then end in
  // handleConnectEnd above and pop the Ctrl-drag-to-void menu instead.
  // Stopping propagation above all three keeps the whole gesture in one
  // place. React replays the capture/bubble path itself, so stopping a
  // synthetic event here really does prevent the handle's own bubble-phase
  // handlers, not just other native listeners.
  //
  // It has to be POINTERDOWN, not mousedown. React Flow's own Pane installs
  // a capture-phase onPointerDownCapture whose whole job is to claim a
  // selection drag before a node or edge can see it, and `selectionKeyCode
  // ="Control"` below means it fires on exactly the modifier this gesture
  // uses. On a target that isn't the pane container itself — a port handle
  // is not — it calls preventDefault() on the pointerdown, and per the
  // Pointer Events spec that suppresses the compatibility mousedown AND the
  // click outright. A mousedown-bound version of this gesture therefore
  // received no event at all and failed completely silently. Binding to
  // pointerdown on the canvas div, which is an ANCESTOR of the pane, means
  // this capture handler runs first and stopPropagation() here keeps the
  // pane's from running — no box-select starts, and nothing suppresses the
  // events. It looked intermittent rather than constant only because
  // React Flow's useKeyPress doesn't set selectionKeyPressed until the
  // document actually observes a Ctrl keydown, so a Ctrl already held
  // before Loom took focus left the pane dormant and the gesture working.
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

    // Swallowed even when nothing gets connected below: the point is that
    // Ctrl+click on a port never falls through to a connect-drag, to the
    // pane's box-select, or to Ctrl's own node multi-select, whatever the
    // lookup finds. preventDefault here is also what stops the follow-up
    // mousedown/click from ever being synthesized.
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
    // Plain connect, never hot-swap: an occupied input gains a second
    // (summed) wire, exactly as a plain drag-connect onto it would.
    void onConnect(connection);
  };

  // Belt and braces for an engine that synthesizes the compatibility mouse
  // events anyway despite the preventDefault above. These only ever swallow
  // — the connect itself happens exactly once, in the pointerdown handler —
  // so a mousedown that does slip through can still never arm a connection
  // drag or a connectOnClick click-connect behind this gesture's back.
  const handlePortMouseEventCapture = (event: React.MouseEvent) => {
    if (!isCtrlPortGesture(event)) return;
    event.preventDefault();
    event.stopPropagation();
  };

  // Additive box select: a Ctrl+drag marquee adds to the current selection
  // instead of replacing it, so several boxes build up one set of nodes.
  // React Flow has no option for this. Its Pane calls
  // resetSelectedElements() when the drag starts, then on every move emits
  // select:false for whatever is outside the box. Both arrive as plain
  // select changes, so the wrappers below turn any select:false aimed at an
  // id selected before the drag back into select:true. Rewriting, not just
  // dropping, matters: the Pane mutates its own internal node's `selected`
  // to false as it emits the change, and only a fresh user node object
  // (which applyNodeChanges makes for any change) gets it re-adopted as
  // selected. A dropped change would leave those nodes out of a group drag.
  //
  // Armed in the canvas div's pointerdown capture, which runs before the
  // Pane's own capture handler starts the box. Disarmed in pointerup capture,
  // before the Pane's pointerup, so a Ctrl+click on empty canvas with no
  // drag still clears the selection the way a plain click does.
  const boxSelectBaseRef = useRef<{ nodes: Set<string>; edges: Set<string> } | null>(null);
  const reactFlowStore = useStoreApi<LoomNode, LoomEdge>();

  // Node visualizers size their canvas for the zoom; redraw them once it settles.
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
    boxSelectBaseRef.current = {
      nodes: new Set(allNodes.filter((n) => n.selected).map((n) => n.id)),
      edges: new Set(allEdges.filter((e) => e.selected).map((e) => e.id)),
    };
  };

  const disarmAdditiveBoxSelect = () => {
    boxSelectBaseRef.current = null;
  };

  const handleNodesChange = useCallback(
    (changes: NodeChange<LoomNode>[]) => {
      const base = boxSelectBaseRef.current;
      onNodesChange(base ? keepBaseSelected(changes, base.nodes) : changes);
    },
    [onNodesChange]
  );

  const handleEdgesChange = useCallback(
    (changes: EdgeChange<LoomEdge>[]) => {
      const base = boxSelectBaseRef.current;
      onEdgesChange(base ? keepBaseSelected(changes, base.edges) : changes);
    },
    [onEdgesChange]
  );

  // The Pane sets nodesSelectionActive from the nodes inside the LAST box
  // only. A box that caught nothing would then hide the selection frame
  // that drags the whole set, even though earlier boxes left nodes selected.
  // Deferred: the Pane writes its own value right after calling this.
  const handleSelectionEnd = () => {
    queueMicrotask(() => {
      if (useGraphStore.getState().nodes.some((n) => n.selected)) {
        reactFlowStore.setState({ nodesSelectionActive: true });
      }
    });
  };

  // Shift+hover-to-delete preview (see the store's own pendingDeleteEdgeId
  // comment): unlike shiftHeldRef above, this needs to be reactive state, not
  // a ref — toggling Shift while already hovering a wire (with the pointer
  // never moving) must still flip the red highlight on/off, which a ref
  // can't trigger a re-render for. hoveredEdgeIdRef tracks which wire (if
  // any) the pointer is currently over; the effect below recomputes
  // pendingDeleteEdgeId whenever either that or shiftDown changes.
  const [shiftDown, setShiftDown] = useState(false);
  const hoveredEdgeIdRef = useRef<number | null>(null);

  // "Drop node on wire" splicing — what edge (if any) `node` is currently
  // sitting on top of, geometrically and port-kind-compatibly. Recomputed
  // fresh off the latest render's `nodes`/`edges` on every call, read through
  // refs so this callback keeps one identity across drag ticks.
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

  // Live splice highlight while dragging: throttled to one hit test per
  // SPLICE_HIT_TEST_INTERVAL_MS on a trailing timer, against the newest
  // dragged node. handleNodeDragStop below still runs its own exact hit test,
  // so the highlight lagging a little never changes what gets committed.
  // Holding Alt while dragging/dropping a node skips the splice entirely:
  // no highlight, no auto-wiring, the node just lands where it's dropped
  // (Alt is the app-wide "place freely" modifier, Ctrl always adds).
  const spliceTimerRef = useRef(0);
  const dragNodeRef = useRef<LoomNode | null>(null);
  const dragNoSpliceRef = useRef(false);
  const handleNodeDrag = useCallback<OnNodeDrag<LoomNode>>(
    (event, node) => {
      dragNodeRef.current = node;
      dragNoSpliceRef.current = event.altKey;
      if (spliceTimerRef.current) return;
      spliceTimerRef.current = window.setTimeout(() => {
        spliceTimerRef.current = 0;
        const dragged = dragNodeRef.current;
        if (!dragged) return;
        setSpliceCandidateEdge(dragNoSpliceRef.current ? null : (findCandidateForNode(dragged)?.edgeId ?? null));
      }, SPLICE_HIT_TEST_INTERVAL_MS);
    },
    [findCandidateForNode, setSpliceCandidateEdge]
  );

  // onNodeDrag only fires on pointer movement, so pressing or releasing Alt
  // while holding still over a wire would leave the highlight stale until
  // the next move. Re-evaluate on the key itself. Palette drags need no
  // equivalent: dragover keeps firing while stationary and carries altKey.
  useEffect(() => {
    const onAltKey = (e: KeyboardEvent) => {
      if (e.key !== "Alt") return;
      const dragged = dragNodeRef.current;
      if (!dragged) return;
      // Stops Windows from moving focus to the window menu on Alt release.
      e.preventDefault();
      const noSplice = e.type === "keydown";
      if (dragNoSpliceRef.current === noSplice) return;
      dragNoSpliceRef.current = noSplice;
      setSpliceCandidateEdge(noSplice ? null : (findCandidateForNode(dragged)?.edgeId ?? null));
    };
    window.addEventListener("keydown", onAltKey);
    window.addEventListener("keyup", onAltKey);
    return () => {
      window.removeEventListener("keydown", onAltKey);
      window.removeEventListener("keyup", onAltKey);
    };
  }, [findCandidateForNode, setSpliceCandidateEdge]);

  const handleNodeDragStop = useCallback(
    async (node: LoomNode, draggedNodes: LoomNode[], noSplice: boolean) => {
      window.clearTimeout(spliceTimerRef.current);
      spliceTimerRef.current = 0;
      dragNodeRef.current = null;
      dragNoSpliceRef.current = false;
      const candidate = noSplice ? null : findCandidateForNode(node);
      setSpliceCandidateEdge(null);
      // draggedNodes covers every node that moved as part of this gesture
      // (the whole selection, for a multi-select drag) — node itself is
      // always included, but guard against an empty/stale array anyway.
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
    (event, node, draggedNodes) =>
      void handleNodeDragStop(node, draggedNodes ?? [], event.altKey),
    [handleNodeDragStop]
  );

  // Handlers handed to <ReactFlow>, given a stable identity.
  const handleConnect = useCallback(
    (connection: Connection) => void onConnect(connection, shiftHeldRef.current),
    [onConnect]
  );
  // One onDelete, not onNodesDelete + onEdgesDelete: on a node delete React
  // Flow also hands every wire touching that node to onEdgesDelete, fired
  // first and unawaited. Each of those became its own disconnectEdge undo
  // step, racing removeNode's own, so one Undo brought the node back with
  // only some of its wires (or a stale local edge list). removeNode already
  // drops a node's wires inside its own undo step, so only the explicitly
  // selected wires between surviving nodes go through disconnectEdge here.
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
      // Shift+click a wire to delete it instantly - replaces the old
      // always-visible "x" button (LevelEdge.tsx) with a modifier
      // gesture, so the wire itself stays uncluttered. Plain click
      // still just selects it (React Flow's own default), same as
      // before.
      if (!event.shiftKey) return;
      // The deleted wire never fires mouseleave, so forget it here, or a
      // later Shift press would preview it again once undo restores it.
      hoveredEdgeIdRef.current = null;
      setPendingDeleteEdge(null);
      void deleteEdge(Number(edge.id));
    },
    [deleteEdge, setPendingDeleteEdge]
  );
  // Shift+hover-to-delete preview (see shiftDown/hoveredEdgeIdRef
  // above) - mouseenter/leave track which wire the pointer is over
  // regardless of Shift; the effect above gates that against
  // shiftDown to decide whether to actually show the red preview.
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
  // Standard node-editor convention: right-clicking a node inside a
  // multi-selection acts on the whole selection, otherwise on that node
  // alone. The visibleIds guard keeps a stray cross-scope selection out,
  // same as Ctrl+D/Ctrl+G.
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
  // React Flow's selection box (drawn after a Ctrl+drag marquee) sits above
  // the nodes, so a right-click on it never reached onNodeContextMenu and
  // opened nothing at all.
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
      // The live highlight handleDragOver was drawing off the dragged
      // *kind* stops making sense the instant a real node exists — the rAF
      // retry below re-derives the real candidate from that actual node.
      setSpliceCandidateEdge(null);
      const kind = event.dataTransfer.getData(DRAG_MIME_TYPE) as DragKind | "";
      if (!kind) {
        // A MIDI file from outside the app (Explorer, or a plugin dragging
        // out its pattern): new Piano Roll at the drop point. The File must
        // be taken now, the DataTransfer empties once this handler returns.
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
      // Alt held on drop: place the node without splicing it onto a wire.
      const noSplice = event.altKey;
      // Set only when the drag originated from the Palette's Plugins/Files
      // tab (Palette.tsx) rather than a plain "Nodes" entry — see those MIME
      // types' own comments for why a second identifier rides alongside kind.
      const pluginId = event.dataTransfer.getData(DRAG_PLUGIN_ID_MIME_TYPE) || null;
      const samplePath = event.dataTransfer.getData(DRAG_SAMPLE_PATH_MIME_TYPE) || null;
      // Set when the drag originated from a Palette entry's presets
      // disclosure (Palette.tsx's PresetRow) rather than the vanilla entry
      // itself — takes priority over pluginId/samplePath below since a
      // preset-created node is already fully configured in one atomic
      // bridge call (see store.addNodeFromPreset), unlike the plugin/sample
      // catalogue's create-then-configure two-step.
      const presetPath = event.dataTransfer.getData(DRAG_PRESET_PATH_MIME_TYPE) || null;
      // Set by the Files tab (FileBrowser.tsx): both create in one bridge
      // call, like a preset, rather than the create-then-configure two-step.
      const midiPath = event.dataTransfer.getData(DRAG_MIDI_PATH_MIME_TYPE) || null;
      const projectItems = event.dataTransfer.getData(DRAG_PROJECT_ITEMS_MIME_TYPE) || null;
      const position = screenToFlowPosition({ x: event.clientX, y: event.clientY });
      void (async () => {
        let newId: number;
        if (projectItems) {
          const { projectPath, ids } = JSON.parse(projectItems) as ProjectDragPayload;
          const newIds = await useGraphStore.getState().importProjectNodes(projectPath, ids, position);
          // Only a lone copy can splice onto the wire under it, below.
          newId = newIds.length === 1 ? newIds[0] : 0;
        } else if (kind === "group") {
          // Node grouping: an empty-group drag (no preset path) creates a
          // brand-new empty Group directly — a generic addNodeAt("group", ...)
          // can never construct one (see nodeKindFromString's own comment).
          // A group PRESET drag (both DRAG_MIME_TYPE="group" and a preset
          // path) restores the captured group instead — same "preset path
          // present takes priority" precedent the non-group branch below
          // already follows for addNodeFromPreset vs addNodeAt.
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
            // Fill the freshly-created empty node in before measuring/
            // splicing, so a catalogue-dragged Plugin/Sampler node gets its
            // real ports (from the loaded plugin/sample) rather than the
            // empty-slot shape.
            if (pluginId) await useGraphStore.getState().instantiatePlugin(newId, pluginId, false, true);
            else if (samplePath) await useGraphStore.getState().loadSampleAtPath(newId, samplePath, true);
          }
        }
        if (newId === 0 || noSplice) return;

        withMeasuredNode(getInternalNode, String(newId), 0, (internal, width, height) => {
          const rect: Rect = { x: internal.internals.positionAbsolute.x, y: internal.internals.positionAbsolute.y, width, height };
          // Read fresh off the store rather than this closure's own
          // nodes/edges — addNodeAt's refresh() already updated the store by
          // now, but this component may not have re-rendered with it yet.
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

  // "Drop node on wire" splicing's live preview for a palette-placed node —
  // the on-canvas-drag case (onNodeDrag below) gets this for free from the
  // real node's own geometry, but a palette drag has no real node yet, only
  // `draggingKind` (Palette.tsx). Approximates one with paletteKindNode/
  // PALETTE_PREVIEW_SIZE, good enough for a live highlight; handleDrop above
  // always re-derives the real candidate from the real node once it exists.
  const handleDragOver = useCallback(
    (event: React.DragEvent) => {
      event.preventDefault();
      // An OS file drag's source usually allows copy only. "move" there
      // makes the drop refused outright, so the drop event never fires.
      if (isExternalFileDrag(event.dataTransfer)) {
        event.dataTransfer.dropEffect = "copy";
        setSpliceCandidateEdge(null);
        return;
      }
      event.dataTransfer.dropEffect = "move";

      // A freshly dropped empty Group has no ports of its own at all (same
      // "never splices while still empty" case PALETTE_KIND_PORTS' own
      // "plugin" entry already documents) — paletteKindNode has no "group"
      // case to build a preview shape from, so this is skipped entirely
      // rather than widening that table for a preview that would always be
      // empty anyway.
      if (!draggingKind || draggingKind === "group" || event.altKey) {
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

  // Cursor left the canvas mid-drag (back over the palette, or out of the
  // window entirely) — drop the live highlight rather than leaving a wire
  // glowing for a splice that's no longer under the cursor. `dragleave`
  // bubbles like `mouseout`, firing every time the pointer crosses onto one
  // of React Flow's own nested elements (a node, an edge, the minimap) even
  // though it's still inside this div — `relatedTarget` is where the
  // pointer actually went, so only truly clear when that's outside the
  // container entirely.
  const handleDragLeave = useCallback(
    (event: React.DragEvent) => {
      if (event.currentTarget.contains(event.relatedTarget as Node | null)) return;
      setSpliceCandidateEdge(null);
    },
    [setSpliceCandidateEdge]
  );

  // Feeds shiftHeldRef for hot-swap connect (see its own comment above) — a
  // plain keydown/keyup pair, not folded into the keybinding listener below,
  // since this tracks a held modifier's current state rather than firing on
  // a single keypress. Also cleared on window blur so a Shift released while
  // focus was elsewhere (e.g. alt-tabbing mid-drag) can't leave it stuck on.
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

  // Shift+hover-to-delete preview, wire-hover half: recomputes whenever
  // either the hovered wire or Shift's own state changes (onEdgeMouseEnter/
  // Leave below only update hoveredEdgeIdRef directly, since a plain pointer
  // move shouldn't need Shift held to re-render the whole canvas). The
  // occupied-input-port half lives in PortRow (DeviceNode.tsx) instead,
  // since that's a per-port hover this component has no visibility into.
  useEffect(() => {
    setPendingDeleteEdge(shiftDown ? hoveredEdgeIdRef.current : null);
  }, [shiftDown, setPendingDeleteEdge]);

  // React Flow has no built-in undo/redo/duplicate/copy-paste/select-all
  // binding — all app-specific state, so every keybinding lives here rather
  // than in the library. No hotkey library is used anywhere in this app;
  // this hand-rolled listener is the one and only precedent to extend.
  useEffect(() => {
    // Read at keypress time, not captured, so this listener does not need to
    // re-bind on every drag tick.
    const selectedVisibleIds = () =>
      useGraphStore
        .getState()
        .nodes.filter((n) => n.selected && visibleIdsRef.current.has(n.id))
        .map((n) => Number(n.id));

    function onKeyDown(e: KeyboardEvent) {
      // Overview panel keybinding isolation: an event that originated
      // inside the Overview panel (a separate React Flow instance/canvas
      // from this one — see OverviewCanvas.tsx) must never reach these
      // app-wide shortcuts. Without this, Ctrl+A while working in the
      // Overview would select every node in the MAIN graph, Ctrl+D would
      // duplicate whatever the main canvas has selected, and Space (below)
      // would toggle transport out from under an Overview control that
      // happens to use Space itself — see the removed spec 2026-08-28-overview-panel-design (git history)'s "Keybinding isolation"
      // section. One guard at the top of this listener covers every branch
      // below, Space included, since they all live in this same function.
      if ((e.target as HTMLElement | null)?.closest?.(".overview-panel")) return;

      if (e.key === "Escape") {
        deselectAll();
        setMenuTarget(null);
        return;
      }

      // Tab hides/shows the left palette. Skipped while typing (Tab still
      // moves between fields there) and inside a dialog (Radix focus trap).
      if (
        e.key === "Tab" &&
        !e.ctrlKey &&
        !e.altKey &&
        !e.metaKey &&
        !e.shiftKey &&
        !isTypingInInput() &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        // Key auto-repeat: holding Tab, Space or R toggled the palette,
        // transport or record arm on and off many times a second.
        if (!e.repeat) togglePalette();
        return;
      }

      // Not inside a dialog either, same as Tab and R: Space there belongs
      // to the focused control (a switch, a button).
      if (
        e.key === " " &&
        !isTypingInInput() &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        if (e.repeat) return;
        // Ctrl+Space pauses, and resumes from where it stopped. Plain
        // Space stays Play/Stop, Stop rewinding to bar 1.
        if (e.ctrlKey || e.metaKey) void useGraphStore.getState().togglePause();
        else void (isPlaying ? stop() : play());
        return;
      }

      // Automation record: R arms or disarms the top bar's Record.
      if (
        e.key.toLowerCase() === "r" &&
        !e.ctrlKey &&
        !e.altKey &&
        !e.metaKey &&
        !e.shiftKey &&
        !isTypingInInput() &&
        !(e.target as HTMLElement | null)?.closest?.('[role="dialog"]')
      ) {
        e.preventDefault();
        if (!e.repeat) void useGraphStore.getState().toggleRecord();
        return;
      }

      if (!(e.ctrlKey || e.metaKey) || isTypingInInput()) return;
      const key = e.key.toLowerCase();

      if (key === "z" && !e.shiftKey) {
        e.preventDefault();
        void undo();
      } else if ((key === "z" && e.shiftKey) || key === "y") {
        e.preventDefault();
        void redo();
      } else if (key === "d") {
        e.preventDefault();
        // Intersected with the current scope's visible ids — same guard
        // Ctrl+G already applies below, so a stray cross-scope selection
        // (e.g. the parent Group box) can't silently get duplicated
        // alongside whatever's actually selected in this scope.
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
        // Rename the one selected node. App.tsx already blocks the
        // WebView's own Ctrl+R reload.
        e.preventDefault();
        const selectedIds = selectedVisibleIds();
        if (selectedIds.length === 1) useGraphStore.getState().requestNodeRename(selectedIds[0]);
      } else if (key === "g") {
        e.preventDefault();
        // Intersected with the current scope's visible ids — see
        // visibleIds's own comment above for why a stray cross-scope
        // selection shouldn't be able to leak into a new group.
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

  // Overview panel: reveal-in-graph. store.ts's revealNodeInGraph already
  // resolved groupViewStack (so the target's ancestor group scope is
  // showing by the time this runs) and marked the node selected — this
  // effect's only remaining job is the actual viewport move, since
  // setCenter is a React Flow method only this component's own
  // ReactFlowProvider instance can reach (the Overview's OverviewCanvas.tsx
  // is a second, separate provider — see that file's own top comment).
  // Centers on the node's own measured midpoint when available (falling
  // back to its raw top-left position for the rare case React Flow hasn't
  // measured it yet), a moderate zoom-in rather than fitView's own zoomed-
  // out default, since the whole point of a reveal is to land the user
  // right on top of the one node they asked for.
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

  // Palette double-click ("pop at the center of canvas, no cable
  // intersection") — Palette.tsx sets pendingCenterAdd since it sits
  // outside Canvas.tsx's own ReactFlowProvider and has no way to compute a
  // viewport-relative position itself (see store.ts's own comment on the
  // field). This effect is the only place that can resolve it:
  // canvasDivRef's real screen rect gives the true visible-canvas center
  // regardless of how wide the Palette/EditorPanel/Overview/MidiPanel
  // around it currently are, and findClearCenterPosition needs
  // visibleEdges/getInternalNode, both only reachable here.
  useEffect(() => {
    if (!pendingCenterAdd) return;
    const request = consumePendingCenterAdd();
    if (!request) return;
    const canvasEl = canvasDivRef.current;
    if (!canvasEl) return;
    const bounds = canvasEl.getBoundingClientRect();
    const center = screenToFlowPosition({ x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2 });
    const position = findClearCenterPosition(center, visibleEdges, getInternalNode);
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
            // Default is 20px, generous enough that a small densely-packed
            // node (Mixer with several inputs, MidiSwitch, etc.) had its
            // adjacent port rows' handles fall inside each other's radius —
            // part of the same "wires attracted to the wrong input" gap
            // isValidConnection above fixes for kind mismatches; this
            // narrows the hit-test itself so a same-kind neighbor one row
            // over stops being an easy accidental snap target too.
            connectionRadius={10}
            // "Drop node on wire" splicing: onNodeDrag lights up the wire a
            // dragged node is currently sitting on (see LevelEdge.tsx's
            // isSpliceCandidate), onNodeDragStop actually commits the splice.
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
            // Ctrl+drag on empty canvas draws a rectangular marquee that
            // selects every node it touches, instead of panning — React
            // Flow's own selection-box feature, just rebound off its
            // default 'Shift' (already spoken for here: wire hot-swap drag
            // and Shift+click wire delete, see the gestures above/below).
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
            {/* The wires' level glow, under the node layer (live/overlay/LiveWires.ts). */}
            {LIVE_WIRES_ELEMENT}
            {/* Every tick-rate visual inside a node is painted here, above the
                node layer (live/overlay/LiveOverlay.ts). */}
            {LIVE_OVERLAY_ELEMENT}
            {LIVE_VISIBILITY_ELEMENT}
            {/* Ctrl+hover a port: the gray cable Ctrl+click would create.
                Inside <ReactFlow> because it draws through a ViewportPortal. */}
            <PortConnectPreview nodes={visibleNodes} edges={visibleEdges} />
            {/* Controls plus the minimap its last button toggles. */}
            {CONTROLS_ELEMENT}
            {/* Sits directly above the minimap in the same corner - see
                panels.css's .debug-overlay offset. Renders nothing unless
                Settings > General's "Debug info" is on. */}
            {DEBUG_OVERLAY_ELEMENT}
            {BREADCRUMB_ELEMENT}
          </ReactFlow>
          </LiveOverlayProvider>
        </div>
      </ContextMenu.Trigger>
      {menuTarget?.type === "node" && <ContextMenu.NodeMenuContent nodeId={menuTarget.id} />}
      {menuTarget?.type === "selection" && <ContextMenu.SelectionMenuContent nodeIds={menuTarget.ids} />}
      {menuTarget?.type === "edge" && <ContextMenu.EdgeMenuContent edgeId={menuTarget.id} />}
      {menuTarget?.type === "pane" && (
        <ContextMenu.PaneMenuContent position={menuTarget.position} onAddNode={(kind, pos) => void addNodeAt(kind, pos)} />
      )}
      {menuTarget?.type === "connect-void" && (
        <ContextMenu.ConnectDropMenuContent
          kinds={menuTarget.compatibleKinds}
          onAddNode={(kind) => void handleConnectVoidAddNode(kind, menuTarget)}
        />
      )}
    </ContextMenu.Root>
  );
}
