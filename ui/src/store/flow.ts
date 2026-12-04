// Backend descriptor to React Flow conversion, graph delta and node
// patch application, and small descriptor helpers the slices share.

import { PORT_COLORS } from "@/lib/portColors";
import { nodeColorStyleVars } from "@/lib/nodeColor";
import { kindFamilyOf } from "@/lib/kindFamily";
import { portKindOfPortMap } from "@/lib/edgeSplice";
import type {
  EdgeDescriptor,
  GraphDelta,
  NodePatch,
  NodeDescriptor,
  NodeKind,
  PortDescriptor,
} from "@/types";
import type { LoomNode, LoomEdge } from "./storeTypes";

// Applies a selection predicate across the full node list, reusing each
// node's own object reference when its `selected` flag doesn't actually
// change rather than spreading every node unconditionally — every node
// renderer is React.memo-wrapped (DeviceNode, MixerNode, FilterNode, etc.),
// several with real per-frame drawing work (Filter's response curve,
// Sampler's ADSR curve, Delay's echo pattern...), so on a large graph a
// wholesale `nodes.map(n => ({ ...n, selected: ... }))` was defeating memo
// for every node at once — measured as a 90ms+ main-thread block (well past
// a 16ms frame budget) selecting/deselecting 600 nodes. Same reuse-if-
// unchanged idea `refresh()` already applies per-node above, and the same
// pattern `enterGroup`/`exitToDepth` below already followed — selectAll/
// deselectAll/duplicateNodes/groupSelection just hadn't caught up to it.
export function applySelection(nodes: LoomNode[], isSelected: (n: LoomNode) => boolean): LoomNode[] {
  let changed = false;
  const next = nodes.map((n) => {
    const selected = isSelected(n);
    if (!!n.selected === selected) return n;
    changed = true;
    return { ...n, selected };
  });
  // Nothing flipped (Escape with nothing selected): keep the array itself,
  // so every whole-array subscriber skips the re-render too.
  return changed ? next : nodes;
}

// Dissolve (Ctrl+X) no longer requires a node to have exactly one input port
// and one output port — any node qualifies as long as at least one of its
// wired inputs and one of its wired outputs share a port kind (audio/audio,
// midi/midi, control/control), same rule the backend's connectEdge enforces.
// Picks the first compatible pair, scanning input edges then output edges in
// port order — deterministic, no picker UI. Any other wires on the node are
// simply dropped when the node is removed, same as deleting any other node.
export function findDissolvePair(
  nodes: LoomNode[],
  edges: LoomEdge[],
  nodeId: number,
): { inEdge: LoomEdge; outEdge: LoomEdge } | null {
  const node = nodes.find((n) => Number(n.id) === nodeId);
  if (!node) return null;
  const portKind = new Map(node.data.ports.map((p) => [p.id, p.kind]));

  const inEdges = edges.filter((e) => e.target === String(nodeId));
  const outEdges = edges.filter((e) => e.source === String(nodeId));

  for (const inEdge of inEdges) {
    const inKind = portKind.get(Number(inEdge.targetHandle));
    for (const outEdge of outEdges) {
      const outKind = portKind.get(Number(outEdge.sourceHandle));
      if (inKind && inKind === outKind) return { inEdge, outEdge };
    }
  }
  return null;
}

// React Flow reserves the type strings "input"/"output"/"default"/"group"
// and applies its own padded/bordered/backgrounded CSS to any node whose
// `type` matches one of them (@xyflow/react/dist/style.css), regardless of
// which component is actually registered to render it. NodeKind::Output
// collides with that, which is what was producing a second background box
// around DeviceNode's own — every native "device" kind maps to one
// non-reserved React Flow type instead; "plugin"/"pianoroll" don't collide
// and pass through unchanged.
export const FLOW_TYPE: Partial<Record<NodeKind, string>> = {
  gain: "device",
  pan: "device",
  // "mixer" is NOT remapped here — bespoke MixerNode.tsx (a live per-input
  // dB meter + Mute button next to each Level knob) passes through
  // unchanged to nodeTypes.mixer, same as "lfo"/"pianoroll"/"sampler" don't
  // need an entry either (see the comment just above).
  //
  // "output" still needs remapping (the reserved-name collision this whole
  // table exists for), but no longer to "device" — bespoke OutputNode.tsx
  // (an embedded live advanced dB meter, nodes/meterShared.tsx's
  // AdvancedDbMeter, reading the edge feeding its one "Audio In" port) now
  // renders it instead, the same "own component, own nodeTypes entry"
  // pattern "mixer" above already established.
  output: "outputnode",
  // M11 nodes: same plain ports+params device shape as gain/pan/mixer, so
  // they render through DeviceNode too — see Canvas.tsx's nodeTypes map.
  // "filter" is NOT listed here (visualizer + shelf types pass) — bespoke
  // FilterNode.tsx (a frequency-response curve) now renders it instead,
  // same "own component, own nodeTypes entry, no reserved-name collision to
  // work around" pattern "lfo"/"meter" already established just below.
  // "oscillator" is NOT listed here either — bespoke OscillatorNode.tsx
  // (14 always-on params grouped by usage rather than DeviceNode's flat
  // one-per-row list, since Oscillator has more params than any other
  // plain-device node) now renders it instead, same "own component, own
  // nodeTypes entry, no reserved-name collision to work around" pattern
  // "filter"/"compressor" already established.
  // "compressor" is NOT listed here (sidechain/GR-meter/Detect pass) —
  // bespoke CompressorNode.tsx (a live gain-reduction visualizer alongside
  // the new Sidechain port) now renders it instead, same "own component,
  // own nodeTypes entry, no reserved-name collision to work around" pattern
  // "filter"/"lfo"/"meter" already established.
  // All three share ModFxNode.tsx: the Rate slot swaps Hz knob and beat
  // length with Sync, like NoiseNode.tsx.
  chorus: "modFx",
  phaser: "modFx",
  flanger: "modFx",
  // "stereoutility" is NOT remapped: bespoke StereoUtilityNode.tsx renders it.
  // "pitchShifter" is NOT remapped: bespoke PitchShifterNode.tsx renders it.
  // Plain ports+params device shapes below:
  // "scaleFit" is NOT remapped: it renders bespoke (ScaleFitNode.tsx, for
  // the Custom-scale keyboard strip) and passes through unchanged to
  // nodeTypes.scaleFit, same as "curveLfo"/"lfo" above. "noiseModulator"
  // is NOT remapped either: bespoke NoiseNode.tsx (a scrolling scope and
  // mode-dependent rows) renders it. Nor are "midiTranspose"/"midiVelocity":
  // MidiTransposeNode.tsx (keyboard shift display) and MidiVelocityNode.tsx
  // (transfer curve) render them.
  // Pure L/R channel routing, no params - see types.ts's own PALETTE_KINDS
  // comment for "stereosplitter"/"stereomerger".
  stereosplitter: "device",
  stereomerger: "device",
  // Equal-power crossfader (two stereo ins, one out, one Balance knob) -
  // plain ports+params device, renders via the generic DeviceNode. Without
  // this remap the React Flow node type falls through to "fade", which has
  // no registered renderer. See Source/Nodes/FadeProcessor.h.
  fade: "device",
  // Modulation system: "lfo" is NOT remapped here — it doesn't collide with
  // any of React Flow's reserved type strings (see the comment above), so
  // it passes through unchanged to nodeTypes.lfo (LfoNode.tsx), same as
  // "pianoroll"/"sampler" just below don't need an entry either. "meter"
  // (bespoke MeterNode.tsx) is the same story — passes through unchanged to
  // nodeTypes.meter. "envelope" (bespoke EnvelopeNode.tsx) is the same
  // story too — passes through unchanged to nodeTypes.envelope, and
  // "envelopeFollower" (bespoke EnvelopeFollowerNode.tsx) likewise. "curveLfo"
  // (bespoke CurveLfoNode.tsx) passes through unchanged to
  // nodeTypes.curveLfo the same way.
  // Node grouping: "group" is one of React Flow's own reserved type
  // strings (see the comment above) — remapped the same way "output" is.
  // Group Input and Group Output share one renderer (GroupIONode.tsx,
  // parameterized on data.kind), registered under one flow-type key.
  group: "nodegroup",
  groupInput: "groupio",
  groupOutput: "groupio",
  // Tunnel In and Tunnel Out share one renderer (TunnelNode.tsx).
  tunnelIn: "tunnel",
  tunnelOut: "tunnel",
  // "delay"/"macro" (bespoke DelayNode.tsx/MacroNode.tsx) and
  // "bandsplitter" (bespoke BandSplitterNode.tsx — three mixer-style
  // ChannelDbMeter strips, one per Low/Mid/High output) are the same
  // "doesn't collide with a reserved type string, passes through
  // unchanged" story as "lfo"/"meter" above — none of the three need an
  // entry here. "recorder" (bespoke RecorderNode.tsx — an armed/recording
  // readout, elapsed time, and a ChannelDbMeter) is the same story too.
};

// The wrapper class that sets --node-kind-color, the cable color the shared
// .node-box__header stripe reads (nodes.css). Same mapping as the palette
// rows, so a node keeps the color it had in the sidebar.
export function nodeFamilyClass(d: NodeDescriptor): string {
  const family = `node-kind--${kindFamilyOf(d.kind, d.ports)}`;
  // Subgraph freeze: nodes.css dims and locks a frozen node's body and
  // badges the target. Wrapper classes, like the family, so no node
  // renderer has to know.
  if (d.frozenBy === undefined) return family;
  return d.frozenBy === d.id ? `${family} node--frozen node--freeze-target` : `${family} node--frozen`;
}

// The freeze target's badge text, read by nodes.css as content: var(--freeze-label).
export function freezeLabel(d: NodeDescriptor): string | undefined {
  if (!d.freeze) return undefined;
  const { startBar, bars, missing } = d.freeze;
  const range = bars === 1 ? `bar ${startBar}` : `bars ${startBar}-${startBar + bars - 1}`;
  return JSON.stringify(missing ? "Frozen, audio missing" : `Frozen, ${range}`);
}

// Everything toFlowNode and patchNodeDescriptor put on the wrapper's style:
// the user color's CSS variables and the freeze badge. Undefined when empty.
export function nodeWrapperStyle(d: NodeDescriptor): LoomNode["style"] {
  const colorStyle = nodeColorStyleVars(d.nodeColor);
  const label = freezeLabel(d);
  if (!label) return colorStyle;
  return { ...colorStyle, ["--freeze-label" as string]: label };
}

export function toFlowNode(d: NodeDescriptor): LoomNode {
  const node: LoomNode = {
    id: String(d.id),
    type: FLOW_TYPE[d.kind] ?? d.kind,
    position: { x: d.x, y: d.y },
    data: d,
    className: nodeFamilyClass(d),
  };
  // Node background color: CSS custom properties on the React Flow node
  // wrapper itself, not inside `data` — see lib/nodeColor.ts's own top
  // comment for why this reaches every node renderer's shared .node-box
  // shell without touching any of them individually. Omitted (not an empty
  // object) when the node has no color, so a colorless node's `style` stays
  // exactly `undefined`, matching every node before this feature existed.
  const style = nodeWrapperStyle(d);
  if (style) node.style = style;
  // PianoRollNode is fixed-size-but-resizable (NodeResizer) with its own
  // internal scrollbars rather than auto-sizing to its (potentially huge,
  // six-octave x many-step) note grid. pianoRollWidth/pianoRollHeight are
  // the user's own persisted resize, same contract as note and meter below.
  if (d.kind === "pianoroll") {
    node.width = d.pianoRollWidth ?? 340;
    node.height = d.pianoRollHeight ?? 260;
  }
  // Note: noteWidth/noteHeight are the user's own persisted resize
  // (NodeDescriptor.noteWidth/noteHeight), seeded here so a reopened project
  // renders at its saved size instead of whatever a fresh NodeResizer would
  // default to. refresh()'s own per-node merge below carries a live
  // `prev.width`/`prev.height` forward unless the backend's size changed.
  if (d.kind === "note") {
    node.width = d.noteWidth ?? 240;
    node.height = d.noteHeight ?? 140;
  }
  // Meter: same "seed from the user's own persisted resize, refresh()'s
  // per-node merge carries a live resize forward" contract as note above.
  if (d.kind === "meter") {
    node.width = d.meterWidth ?? 280;
    node.height = d.meterHeight ?? 364;
  }
  return node;
}

// refresh() keeps a node's client-side size only while the backend's own
// saved size is unchanged. A difference means undo, redo or a loaded project
// moved it, and the backend's value has to reach the canvas.
export function sameBackendSize(a: NodeDescriptor, b: NodeDescriptor): boolean {
  return (
    a.pianoRollWidth === b.pianoRollWidth &&
    a.pianoRollHeight === b.pianoRollHeight &&
    a.noteWidth === b.noteWidth &&
    a.noteHeight === b.noteHeight &&
    a.meterWidth === b.meterWidth &&
    a.meterHeight === b.meterHeight
  );
}

// The color a cable/port renders in is derived from the *source* port's
// kind (audio/midi/control) — an edge has no kind of its own, so this
// looks the source node/port up from the current node list. See
// lib/portColors.ts.
export function toFlowEdge(e: EdgeDescriptor, nodesById: Map<number, NodeDescriptor>): LoomEdge {
  const color = PORT_COLORS[portKindOfPortMap(nodesById, e.fromNode, e.fromPort) ?? "audio"];

  return {
    id: String(e.id),
    // Renders via LevelEdge.tsx (registered as edgeTypes.level in
    // Canvas.tsx) instead of React Flow's unstyled default — it reads its
    // own level straight out of the store's edgeLevels slice so the 30Hz
    // meter-update tick only re-renders that one wire, not the whole list.
    type: "level",
    source: String(e.fromNode),
    sourceHandle: String(e.fromPort),
    target: String(e.toNode),
    targetHandle: String(e.toPort),
    style: { stroke: color, strokeWidth: 2 },
    data: e,
  };
}

// Patches local nodes/edges from a GraphDelta (removeNode/duplicateNodes/
// createGroup) instead of a full refresh() — see GraphDelta's own comment
// in types.ts for why these three can't just locally compute their own
// effect the way onNodeDragStop/onEdgesDelete do. Removed ids drop out,
// reparented survivors (ungroupNode's member promotion) get their
// parentGroupId patched in place, and addedNodes/addedEdges are appended —
// same toFlowNode/toFlowEdge conversion refresh() itself uses, so a node
// added this way is indistinguishable from one that came through a full
// fetch.
// `sizeFromBackend`: an updated node keeps its client-side size only while
// the backend's own saved size is unchanged, as refresh() does. Undo and
// redo pass it, since the step may be a resize.
export function applyGraphDelta(
  delta: GraphDelta,
  nodes: LoomNode[],
  edges: LoomEdge[],
  sizeFromBackend = false
): { nodes: LoomNode[]; edges: LoomEdge[] } {
  const removedNodeIds = new Set(delta.removedNodeIds.map(String));
  const removedEdgeIds = new Set(delta.removedEdgeIds.map(String));
  const reparentedById = new Map(delta.reparented.map((r) => [String(r.id), r.parentGroupId]));

  const patchedNodes = nodes
    .filter((n) => !removedNodeIds.has(n.id))
    .map((n) => {
      const parentGroupId = reparentedById.get(n.id);
      return parentGroupId === undefined ? n : { ...n, data: { ...n.data, parentGroupId } };
    });
  // updatedNodes: survivors edited in place (an ancestor Group that lost a
  // mirror knob). Swapped in like applyNodePatch does, keeping selection
  // and size.
  const updatedById = new Map((delta.updatedNodes ?? []).map((d) => [String(d.id), d]));
  const refreshedNodes =
    updatedById.size === 0
      ? patchedNodes
      : patchedNodes.map((n) => {
          const d = updatedById.get(n.id);
          if (!d) return n;
          const next = toFlowNode(d);
          next.selected = n.selected;
          if (!sizeFromBackend || sameBackendSize(n.data, d)) {
            if (n.width != null) next.width = n.width;
            if (n.height != null) next.height = n.height;
          }
          return next;
        });
  const newNodes = [...refreshedNodes, ...delta.addedNodes.map(toFlowNode)];

  const nodesById = new Map(newNodes.map((n) => [n.data.id, n.data]));
  const newEdges = [
    ...edges.filter((e) => !removedEdgeIds.has(e.id)),
    ...delta.addedEdges.map((e) => toFlowEdge(e, nodesById)),
  ];

  return { nodes: newNodes, edges: newEdges };
}

// Rewrites one node's descriptor in place, leaving every other node object
// untouched so React.memo keeps skipping them. Used by the rename/color
// actions: each one changes only a label or a color on a node the frontend
// already holds, so the full getGraphState() refetch they used to trigger
// (a param walk over every node, seconds on a heavy-plugin graph) was a
// visible freeze bought purely to re-read a string we just sent.
export function patchNodeDescriptor(
  nodes: LoomNode[],
  nodeId: number,
  patch: (d: NodeDescriptor) => NodeDescriptor
): LoomNode[] {
  const idStr = String(nodeId);
  return nodes.map((n) => {
    if (n.id !== idStr) return n;
    const data = patch(n.data);
    const style = nodeWrapperStyle(data);
    const next: LoomNode = { ...n, data, className: nodeFamilyClass(data) };
    if (style) next.style = style;
    else delete next.style;
    return next;
  });
}

// Applies a NodePatch: swaps in the fresh descriptors of the node(s) the
// edit changed, drops the wires it removed, and rebuilds any wire touching
// those nodes whose descriptor changed (a Mixer input removal re-points
// survivors in place), instead of a full refresh(). The full getGraphState()
// refetch these actions used to do froze the UI for seconds on a heavy
// project. Keeps each node's selection and size, and reuses every unchanged
// edge object, like refresh()'s own merge.
export function applyNodePatch(
  patch: NodePatch,
  nodes: LoomNode[],
  edges: LoomEdge[]
): { nodes: LoomNode[]; edges: LoomEdge[] } {
  const fresh = new Map([patch.node, ...patch.extraNodes].map((d) => [String(d.id), d]));
  const patchedNodes = nodes.map((n) => {
    const d = fresh.get(n.id);
    if (!d) return n;
    const next = toFlowNode(d);
    next.selected = n.selected;
    if (n.width != null) next.width = n.width;
    if (n.height != null) next.height = n.height;
    return next;
  });

  const removed = new Set(patch.removedEdgeIds.map(String));
  let patchedEdges = removed.size === 0 ? edges : edges.filter((e) => !removed.has(e.id));

  if (patch.edges.length > 0) {
    const nodesById = new Map(patchedNodes.map((n) => [n.data.id, n.data]));
    const freshEdges = new Map(patch.edges.map((e) => [String(e.id), e]));
    const seen = new Set<string>();
    let changed = false;
    const merged = patchedEdges.map((e) => {
      const d = freshEdges.get(e.id);
      if (!d) return e;
      seen.add(e.id);
      if (JSON.stringify(e.data) === JSON.stringify(d)) return e;
      changed = true;
      return toFlowEdge(d, nodesById);
    });
    for (const [id, d] of freshEdges) {
      if (seen.has(id)) continue;
      changed = true;
      merged.push(toFlowEdge(d, nodesById));
    }
    if (changed) patchedEdges = merged;
  }

  return { nodes: patchedNodes, edges: patchedEdges };
}

// The whole set() payload of a NodePatch-returning action: the patched
// node/edges plus the sync scalars the patch carries, so no follow-up
// syncState() round trip is needed either.
export function nodePatchState(patch: NodePatch, nodes: LoomNode[], edges: LoomEdge[]) {
  return {
    ...applyNodePatch(patch, nodes, edges),
    canUndo: patch.canUndo,
    canRedo: patch.canRedo,
    tempo: patch.tempo,
    isPlaying: patch.isPlaying,
    lastError: null,
  };
}

// Mirrors the backend's "only sent when non-empty" contract for `name`.
export function withName(d: NodeDescriptor, name: string): NodeDescriptor {
  const next: NodeDescriptor = { ...d, name };
  if (!name) delete next.name;
  return next;
}

export function renamePorts(
  ports: PortDescriptor[],
  match: (p: PortDescriptor) => boolean,
  name: (p: PortDescriptor) => string
): PortDescriptor[] {
  return ports.map((p) => (match(p) ? { ...p, name: name(p) } : p));
}
