// Memoized lookups components read from store state: edges into a
// port, MIDI mappings on a param, modulation spans and automation.

import type { Arrangement, MidiMapping } from "@/types";
import type { LoomNode, LoomEdge, GraphStore } from "./storeTypes";

// Per-key lookups over `edges` and `midiMappings`, for components rendered
// once per param (ParamKnob, ~470 on a heavy graph). They used to select the
// whole array and re-filter it on every render, so any edge or mapping change
// re-rendered and re-filtered every knob. An index is rebuilt once per new
// array identity (memoized in a WeakMap, so it can only be as stale as the
// array it was built from) and a lookup hands back the SAME array for the
// same key until that key's contents change identity, with one shared frozen
// empty array for "nothing here" - so a zustand selector returning it stays
// referentially stable.
export const NO_EDGES: readonly LoomEdge[] = Object.freeze([]);
export const NO_MIDI_MAPPINGS: readonly MidiMapping[] = Object.freeze([]);
export const edgesByTargetIndex = new WeakMap<readonly LoomEdge[], Map<string, LoomEdge[]>>();
export const midiMappingsByParamIndex = new WeakMap<readonly MidiMapping[], Map<string, MidiMapping[]>>();

/** Every edge landing on `nodeId`'s input port `port` (a param's mapped Control port). */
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

/** Every captured MIDI Learn mapping targeting exactly this (nodeId, paramId). */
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

// Native output range of every Control Out port, "nodeId:portId" keyed, same
// per-array cache shape as the indexes above. A port without one reads as
// [-1, 1], ModulationRoute::sourceRange's own default.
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
 * How far below and above its base a param can be pushed by these Control
 * edges and MIDI mappings, as [down, up] fractions of the knob's travel. The
 * same per-route formula as ModulationRouter's modulationContribution(): a
 * bipolar route scales the source's native range by amount/2, a unipolar one
 * remaps the source to [0, 1] and scales by amount. Fraction space, so a
 * logarithmic knob reads it exactly like a linear one.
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
  // A mapping's source is always published as [-1, 1] (GraphModel's MIDI route build).
  for (const m of mappings) add(m.amount, m.unipolar, DEFAULT_CONTROL_RANGE);
  return [down, up];
}

// One Set of "nodeId:paramId" per arrangement object, same per-array cache
// shape as the two indexes above: ~470 ParamKnobs ask on every store update.
export const automatedParamsIndex = new WeakMap<Arrangement, Set<string>>();

/**
 * True when an arrangement automation lane drives this knob. A Group's
 * mirrored knob reports its source param's lane; only Group knobs pay for
 * that lookup.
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
