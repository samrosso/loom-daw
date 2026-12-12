// Descriptor to React Flow conversion and delta patching.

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

// Reuses unchanged node objects, keeping React.memo effective.
// A full spread blocked 90ms+ on 600 nodes.
export function applySelection(nodes: LoomNode[], isSelected: (n: LoomNode) => boolean): LoomNode[] {
  let changed = false;
  const next = nodes.map((n) => {
    const selected = isSelected(n);
    if (!!n.selected === selected) return n;
    changed = true;
    return { ...n, selected };
  });
  // Nothing flipped: keep the same array.
  return changed ? next : nodes;
}

// Ctrl+X dissolve: one wired input and output sharing a kind.
// First pair in port order. Other wires are dropped.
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

// React Flow styles "input", "output", "default" and "group" types.
// Remap kinds to non-reserved type names.
export const FLOW_TYPE: Partial<Record<NodeKind, string>> = {
  gain: "device",
  pan: "device",
  // Output must remap. OutputNode.tsx renders it.
  output: "outputnode",
  // Palette-less kinds fall back to the generic device.
  input: "device",
  feedbackDelay: "device",
  unknown: "device",
  // Kinds not listed use their own nodeTypes entry.
  // Chorus and siblings share ModFxNode.tsx.
  chorus: "modFx",
  phaser: "modFx",
  flanger: "modFx",
  // Plain ports and params devices:
  stereosplitter: "device",
  stereomerger: "device",
  // Without this remap "fade" has no renderer.
  fade: "device",
  chord: "device",
  // "group" is reserved. Both Group IO kinds share a renderer.
  group: "nodegroup",
  groupInput: "groupio",
  groupOutput: "groupio",
  // Both tunnel kinds share TunnelNode.tsx.
  tunnelIn: "tunnel",
  tunnelOut: "tunnel",
};

// Wrapper class setting --node-kind-color for the header stripe.
export function nodeFamilyClass(d: NodeDescriptor): string {
  const family = `node-kind--${kindFamilyOf(d.kind, d.ports)}`;
  // Frozen nodes are dimmed and locked via wrapper classes.
  if (d.frozenBy === undefined) return family;
  return d.frozenBy === d.id ? `${family} node--frozen node--freeze-target` : `${family} node--frozen`;
}

// Badge text, read by nodes.css as var(--freeze-label).
export function freezeLabel(d: NodeDescriptor): string | undefined {
  if (!d.freeze) return undefined;
  const { startBar, bars, missing } = d.freeze;
  const range = bars === 1 ? `bar ${startBar}` : `bars ${startBar}-${startBar + bars - 1}`;
  return JSON.stringify(missing ? "Frozen, audio missing" : `Frozen, ${range}`);
}

// Wrapper style: color variables and freeze badge, or undefined.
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
  // Colorless nodes keep `style` undefined. See lib/nodeColor.ts.
  const style = nodeWrapperStyle(d);
  if (style) node.style = style;
  // Piano Roll is user-resizable with internal scrollbars.
  if (d.kind === "pianoroll") {
    node.width = d.pianoRollWidth ?? 340;
    node.height = d.pianoRollHeight ?? 260;
  }
  // Seed the user's saved size.
  if (d.kind === "note") {
    node.width = d.noteWidth ?? 240;
    node.height = d.noteHeight ?? 140;
  }
  // Meter: same as note.
  if (d.kind === "meter") {
    node.width = d.meterWidth ?? 280;
    node.height = d.meterHeight ?? 364;
  }
  return node;
}

// Keep client size only while the saved size is unchanged.
// Undo, redo or load must reach the canvas.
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

// A cable takes its source port's kind color.
export function toFlowEdge(e: EdgeDescriptor, nodesById: Map<number, NodeDescriptor>): LoomEdge {
  const color = PORT_COLORS[portKindOfPortMap(nodesById, e.fromNode, e.fromPort) ?? "audio"];

  return {
    id: String(e.id),
    // LevelEdge reads its own level, so ticks stay local.
    type: "level",
    source: String(e.fromNode),
    sourceHandle: String(e.fromPort),
    target: String(e.toNode),
    targetHandle: String(e.toPort),
    style: { stroke: color, strokeWidth: 2 },
    data: e,
  };
}

// Applies a GraphDelta instead of a full refresh().
// Added nodes convert exactly as refresh() would.
// `sizeFromBackend`: undo and redo may revert a resize.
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
  // Edited survivors keep selection and size.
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

// Rewrites one node's descriptor, leaving others memoized.
// A full refetch froze the UI for seconds.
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

// Applies a NodePatch instead of a full refresh().
// Rebuilds wires touching changed nodes. Reuses the rest.
// Keeps selection and size.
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

// set() payload for a NodePatch, sync scalars included.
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

// `name` is only sent when non-empty.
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
