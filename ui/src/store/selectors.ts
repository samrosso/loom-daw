// Memoized lookups over store state.

import type { Arrangement, MidiMapping } from "@/types";
import type { LoomNode, LoomEdge, GraphStore } from "./storeTypes";

// Per-key lookups for per-param components, ~470 on heavy graphs.
// Indexes are cached per array in a WeakMap.
// Unchanged keys return the same array, keeping selectors stable.
export const NO_EDGES: readonly LoomEdge[] = Object.freeze([]);
export const NO_MIDI_MAPPINGS: readonly MidiMapping[] = Object.freeze([]);
export const edgesByTargetIndex = new WeakMap<readonly LoomEdge[], Map<string, LoomEdge[]>>();
export const midiMappingsByParamIndex = new WeakMap<readonly MidiMapping[], Map<string, MidiMapping[]>>();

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
    for (const e of s.edges) {
      const key = `${e.target}:${e.targetHandle}`;
      const list = index.get(key);
      if (list === undefined) index.set(key, [e]);
      else list.push(e);
    }
    edgesByTargetIndex.set(s.edges, index);
  }
  return index.get(`${nodeId}:${port}`) ?? NO_EDGES;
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
    for (const m of s.midiMappings) {
      const key = `${m.targetNodeId}:${m.targetParamId}`;
      const list = index.get(key);
      if (list === undefined) index.set(key, [m]);
      else list.push(m);
    }
    midiMappingsByParamIndex.set(s.midiMappings, index);
  }
  return index.get(`${nodeId}:${paramId}`) ?? NO_MIDI_MAPPINGS;
}

// Control Out ranges keyed "nodeId:portId". Default is [-1, 1].
export const controlSourceRangeIndex = new WeakMap<readonly LoomNode[], Map<string, readonly [number, number]>>();
export const DEFAULT_CONTROL_RANGE: readonly [number, number] = [-1, 1];

export function controlSourceRange(s: Pick<GraphStore, "nodes">, nodeId: string, portId: string | null | undefined) {
  let index = controlSourceRangeIndex.get(s.nodes);
  if (index === undefined) {
    index = new Map();
    for (const n of s.nodes) {
      for (const p of n.data.ports) {
        if (p.controlRangeMin !== undefined && p.controlRangeMax !== undefined) {
          index.set(`${n.id}:${p.id}`, [p.controlRangeMin, p.controlRangeMax]);
        }
      }
    }
    controlSourceRangeIndex.set(s.nodes, index);
  }
  return index.get(`${nodeId}:${portId}`) ?? DEFAULT_CONTROL_RANGE;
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
    const desc = s.nodes.find((n) => n.data.id === node);
    if (desc?.data.kind !== "group") return false;
    const p = desc.data.params.find((x) => x.id === param);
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
    const p = nodes.find((n) => n.data.id === node)?.data.params.find((x) => x.id === param);
    if (p === undefined) return undefined;
    if (p.options !== undefined || p.groupExposedFromNode === undefined || p.groupExposedFromParam === undefined)
      return p.options;
    node = p.groupExposedFromNode;
    param = p.groupExposedFromParam;
  }
  return undefined;
}
