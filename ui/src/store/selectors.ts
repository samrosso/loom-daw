// Memoized lookups over store state.

import type { Arrangement, MidiMapping } from "@/types";
import type { LoomNode, LoomEdge, GraphStore } from "./storeTypes";

// Per-key lookups for per-param components, ~470 on heavy graphs.
// Indexes are cached per array in a WeakMap.
// Unchanged keys return the same array, keeping selectors stable.
export const NO_EDGES: readonly LoomEdge[] = Object.freeze([]);
export const NO_MIDI_MAPPINGS: readonly MidiMapping[] = Object.freeze([]);
type Nested<T> = Map<number, Map<number, T[]>>;
export const edgesByTargetIndex = new WeakMap<readonly LoomEdge[], Nested<LoomEdge>>();
export const midiMappingsByParamIndex = new WeakMap<readonly MidiMapping[], Nested<MidiMapping>>();

function pushNested<T>(index: Nested<T>, a: number, b: number, item: T) {
  let inner = index.get(a);
  if (inner === undefined) index.set(a, (inner = new Map()));
  const list = inner.get(b);
  if (list === undefined) inner.set(b, [item]);
  else list.push(item);
}

/** Edges landing on `nodeId`'s input `port`. */
export function edgesTargeting(
  s: Pick<GraphStore, "edges">,
  nodeId: number,
  port: number | undefined
): readonly LoomEdge[] {
  if (port === undefined) return NO_EDGES;
  let index = edgesByTargetIndex.get(s.edges);
  if (index === undefined) {
    index = new Map();
    for (const e of s.edges) pushNested(index, Number(e.target), Number(e.targetHandle), e);
    edgesByTargetIndex.set(s.edges, index);
  }
  return index.get(nodeId)?.get(port) ?? NO_EDGES;
}

/** MIDI mappings targeting this param. */
export function midiMappingsForParam(
  s: Pick<GraphStore, "midiMappings">,
  nodeId: number,
  paramId: number
): readonly MidiMapping[] {
  let index = midiMappingsByParamIndex.get(s.midiMappings);
  if (index === undefined) {
    index = new Map();
    for (const m of s.midiMappings) pushNested(index, m.targetNodeId, m.targetParamId, m);
    midiMappingsByParamIndex.set(s.midiMappings, index);
  }
  return index.get(nodeId)?.get(paramId) ?? NO_MIDI_MAPPINGS;
}

// Node drag replaces `nodes` every event but keeps each descriptor.
// Per-descriptor caches survive that. Only the id index is rebuilt.
const dataByIdIndex = new WeakMap<readonly LoomNode[], Map<number, LoomNode["data"]>>();

function nodeDataById(nodes: readonly LoomNode[], id: number): LoomNode["data"] | undefined {
  let index = dataByIdIndex.get(nodes);
  if (index === undefined) {
    index = new Map();
    for (const n of nodes) index.set(n.data.id, n.data);
    dataByIdIndex.set(nodes, index);
  }
  return index.get(id);
}

export const DEFAULT_CONTROL_RANGE: readonly [number, number] = [-1, 1];
const controlRangesByDescriptor = new WeakMap<LoomNode["data"], Map<number, readonly [number, number]>>();

// Control Out ranges per output port. Default is [-1, 1].
export function controlSourceRange(s: Pick<GraphStore, "nodes">, nodeId: string, portId: string | null | undefined) {
  const data = nodeDataById(s.nodes, Number(nodeId));
  if (data === undefined || portId === null || portId === undefined) return DEFAULT_CONTROL_RANGE;
  let ranges = controlRangesByDescriptor.get(data);
  if (ranges === undefined) {
    ranges = new Map();
    for (const p of data.ports) {
      if (p.controlRangeMin !== undefined && p.controlRangeMax !== undefined) {
        ranges.set(p.id, [p.controlRangeMin, p.controlRangeMax]);
      }
    }
    controlRangesByDescriptor.set(data, ranges);
  }
  return ranges.get(Number(portId)) ?? DEFAULT_CONTROL_RANGE;
}

/**
 * [down, up] knob-travel fractions that routes can push a param.
 * Same formula as ModulationRouter's modulationContribution().
 */
export function modulationSpan(
  s: Pick<GraphStore, "nodes">,
  edges: readonly LoomEdge[],
  mappings: readonly MidiMapping[]
): [number, number] {
  let down = 0;
  let up = 0;
  const add = (amount: number, unipolar: boolean, range: readonly [number, number]) => {
    const scale = unipolar ? amount : amount * 0.5;
    const a = unipolar ? 0 : range[0] * scale;
    const b = unipolar ? scale : range[1] * scale;
    down += Math.min(a, b);
    up += Math.max(a, b);
  };
  for (const e of edges) {
    if (e.data === undefined) continue;
    add(e.data.amount, e.data.unipolar, controlSourceRange(s, e.source, e.sourceHandle));
  }
  // Mapping sources are always [-1, 1].
  for (const m of mappings) add(m.amount, m.unipolar, DEFAULT_CONTROL_RANGE);
  return [down, up];
}

// "nodeId:paramId" set, cached per arrangement.
export const automatedParamsIndex = new WeakMap<Arrangement, Set<string>>();

/**
 * True when an automation lane drives this knob.
 * Group mirrors report their source's lane.
 */
export function isParamAutomated(
  s: Pick<GraphStore, "arrangement" | "nodes">,
  nodeId: number,
  paramId: number,
  isGroupKnob: boolean
): boolean {
  let set = automatedParamsIndex.get(s.arrangement);
  if (set === undefined) {
    set = new Set(s.arrangement.lanes.filter((l) => l.kind === "automation").map((l) => `${l.nodeId}:${l.paramId}`));
    automatedParamsIndex.set(s.arrangement, set);
  }
  if (set.has(`${nodeId}:${paramId}`)) return true;
  if (set.size === 0 || !isGroupKnob) return false;
  let node = nodeId;
  let param = paramId;
  for (let guard = 0; guard < 32; guard++) {
    if (set.has(`${node}:${param}`)) return true;
    const desc = nodeDataById(s.nodes, node);
    if (desc?.kind !== "group") return false;
    const p = desc.params.find((x) => x.id === param);
    if (p?.groupExposedFromNode === undefined || p.groupExposedFromParam === undefined) return false;
    node = p.groupExposedFromNode;
    param = p.groupExposedFromParam;
  }
  return false;
}

/**
 * A stepped param's choice names, from C++.
 * Group mirrors carry none, so follow them to the source.
 * Returns the stored array, stable as a selector.
 */
export function paramOptions(
  nodes: readonly LoomNode[],
  nodeId: number,
  paramId: number
): readonly string[] | undefined {
  let node = nodeId;
  let param = paramId;
  for (let guard = 0; guard < 32; guard++) {
    const p = nodeDataById(nodes, node)?.params.find((x) => x.id === param);
    if (p === undefined) return undefined;
    if (p.options !== undefined || p.groupExposedFromNode === undefined || p.groupExposedFromParam === undefined)
      return p.options;
    node = p.groupExposedFromNode;
    param = p.groupExposedFromParam;
  }
  return undefined;
}

export function paramAffectsLatency(nodes: readonly LoomNode[], nodeId: number, paramId: number): boolean {
  let node = nodeId;
  let param = paramId;
  for (let guard = 0; guard < 32; guard++) {
    const p = nodeDataById(nodes, node)?.params.find((x) => x.id === param);
    if (p?.groupExposedFromNode === undefined || p.groupExposedFromParam === undefined) return !!p?.affectsLatency;
    node = p.groupExposedFromNode;
    param = p.groupExposedFromParam;
  }
  return false;
}
