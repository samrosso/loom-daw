/**
 * Piano Roll v2 phase 4: the lane stack under the notes.
 *
 * Two families. Note lanes (Velocity, Chance) draw a value of each note and
 * edit the notes themselves. Curve lanes (CC, pitch bend, mod) are the
 * node's own data, GraphTypes.h's PianoRollLane, sent to the backend with
 * setPianoRollLanes. Which lanes show, in what order and how tall, is view
 * state in NodeDescriptor.editorView; a curve lane the view does not list
 * yet shows at the bottom.
 */
import type { PianoRollLane, PianoRollLanePoint } from "@/types";
import { MAX_PIANO_ROLL_LANES, MAX_PIANO_ROLL_LANE_POINTS } from "@/types";

export interface LaneView {
  key: string; // "velocity", "chance", or "lane:<id>"
  h: number;
}

export const DEFAULT_LANE_H = 64;
export const MIN_LANE_H = 36;
export const MAX_LANE_H = 240;
export const DEFAULT_LANES: LaneView[] = [{ key: "velocity", h: DEFAULT_LANE_H }];

export type ShownLaneKind = "velocity" | "chance" | "cc" | "bend" | "mod";

export interface ShownLane {
  key: string;
  h: number;
  kind: ShownLaneKind;
  label: string;
  data: PianoRollLane | null;
}

export function laneKey(lane: PianoRollLane): string {
  return `lane:${lane.id}`;
}

export function parseLaneViews(raw: unknown): LaneView[] {
  if (!Array.isArray(raw)) return DEFAULT_LANES;
  const out: LaneView[] = [];
  for (const item of raw) {
    if (typeof item !== "object" || item === null) continue;
    const o = item as Record<string, unknown>;
    if (typeof o.key !== "string" || out.some((l) => l.key === o.key)) continue;
    const h = typeof o.h === "number" && Number.isFinite(o.h) ? Math.min(MAX_LANE_H, Math.max(MIN_LANE_H, o.h)) : DEFAULT_LANE_H;
    out.push({ key: o.key, h });
  }
  // Velocity is always there.
  if (!out.some((l) => l.key === "velocity")) out.unshift({ key: "velocity", h: DEFAULT_LANE_H });
  return out;
}

/** The lanes to draw, top to bottom, with their data. */
export function resolveLanes(views: LaneView[], data: PianoRollLane[]): ShownLane[] {
  const out: ShownLane[] = [];
  const shown = new Set<string>();
  let modIndex = 0;
  const modNumber = new Map<number, number>();
  for (const lane of data) if (lane.kind === 2) modNumber.set(lane.id, ++modIndex);
  const describe = (lane: PianoRollLane): Pick<ShownLane, "kind" | "label"> =>
    lane.kind === 0
      ? { kind: "cc", label: `CC ${lane.cc}` }
      : lane.kind === 1
        ? { kind: "bend", label: "Bend" }
        : { kind: "mod", label: `Mod ${modNumber.get(lane.id) ?? ""}` };

  for (const v of views) {
    if (v.key === "velocity") out.push({ key: v.key, h: v.h, kind: "velocity", label: "Vel", data: null });
    else if (v.key === "chance") out.push({ key: v.key, h: v.h, kind: "chance", label: "Chance", data: null });
    else {
      const lane = data.find((l) => laneKey(l) === v.key);
      if (!lane) continue;
      out.push({ key: v.key, h: v.h, data: lane, ...describe(lane) });
    }
    shown.add(v.key);
  }
  for (const lane of data) if (!shown.has(laneKey(lane))) out.push({ key: laneKey(lane), h: DEFAULT_LANE_H, data: lane, ...describe(lane) });
  return out;
}

export function nextLaneId(data: PianoRollLane[]): number | null {
  if (data.length >= MAX_PIANO_ROLL_LANES) return null;
  for (let id = 1; id <= MAX_PIANO_ROLL_LANES; id++) if (!data.some((l) => l.id === id)) return id;
  return null;
}

// Controllers worth a one-click entry in the add menu.
export const COMMON_CCS: [number, string][] = [
  [1, "Mod wheel"],
  [2, "Breath"],
  [7, "Volume"],
  [10, "Pan"],
  [11, "Expression"],
  [64, "Sustain"],
  [71, "Resonance"],
  [74, "Cutoff"],
  [91, "Reverb send"],
  [93, "Chorus send"],
];

// AutomationCurve.h's automationTensionShape, hand-synced.
function tensionShape(t: number, tension: number): number {
  const k = 6 * Math.min(1, Math.max(-1, tension));
  if (Math.abs(k) < 1e-3) return t;
  return (1 - Math.exp(-k * t)) / (1 - Math.exp(-k));
}

/** A lane's value at `beat`: held before its first point and after its last. */
export function curveValueAt(points: PianoRollLanePoint[], beat: number): number {
  if (points.length === 0) return 0;
  if (beat <= points[0].beat) return points[0].value;
  const last = points[points.length - 1];
  if (beat >= last.beat) return last.value;
  let i = 0;
  while (i < points.length - 2 && points[i + 1].beat <= beat) i++;
  const a = points[i];
  const b = points[i + 1];
  const span = b.beat - a.beat;
  if (span <= 0) return b.value;
  return a.value + (b.value - a.value) * tensionShape((beat - a.beat) / span, a.tension ?? 0);
}

export function sortPoints(points: PianoRollLanePoint[]): PianoRollLanePoint[] {
  return [...points].sort((a, b) => a.beat - b.beat).slice(0, MAX_PIANO_ROLL_LANE_POINTS);
}

/**
 * A painted stroke: one point per grid step between `from` and `to`, at the
 * values `valueAt` gives, replacing the lane's points in that span.
 */
export function paintPoints(
  points: PianoRollLanePoint[],
  from: number,
  to: number,
  step: number,
  valueAt: (beat: number) => number
): PianoRollLanePoint[] {
  const lo = Math.min(from, to);
  const hi = Math.max(from, to);
  const first = Math.floor(lo / step + 1e-9) * step;
  const kept = points.filter((p) => p.beat < first - 1e-9 || p.beat > hi + 1e-9);
  const painted: PianoRollLanePoint[] = [];
  for (let b = first; b <= hi + 1e-9; b += step) painted.push({ beat: b, value: Math.min(1, Math.max(0, valueAt(b))) });
  return sortPoints([...kept, ...painted]);
}

export function laneColor(kind: ShownLaneKind): string {
  return kind === "mod" ? "purple-400" : kind === "chance" ? "sky-400" : "amber-500";
}
