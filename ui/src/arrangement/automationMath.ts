/**
 * Pure helpers for arrangement automation lanes
 * (the removed spec 2026-11-05-arrangement-automation-design (git history)):
 * curve evaluation, the tension bend, and every point edit as a function
 * from one point list to the next. No React, no store.
 *
 * Values are fractions of the knob's sweep, [0, 1]. Point offsets are
 * beats from the clip start, so a clip carries its curve when it moves.
 *
 * automationTensionShape and evaluatePoints duplicate
 * Source/Graph/AutomationCurve.h (AGENTS.md gotcha #8): keep them in step.
 */
import type { ArrangementAutomationPoint } from "@/types";

const EPS = 1e-6;

// Mirrors ArrangementTypes.h's arrangementLimits::maxPointsPerClip.
export const MAX_POINTS_PER_CLIP = 512;

// The gap between a painted step's last point and the next step's first,
// in beats: a near-vertical jump, a 64th of a sixteenth.
export const PAINT_STEP_GAP_BEATS = 0.25 / 64;

/** Tension 0 is straight; positive rises early, negative late. -c mirrors c. */
export function automationTensionShape(t: number, tension: number): number {
  const k = 6 * Math.max(-1, Math.min(1, tension));
  if (Math.abs(k) < 1e-3) return t;
  return (1 - Math.exp(-k * t)) / (1 - Math.exp(-k));
}

/** The curve's value at `offset` beats into its clip. Holds the end points' values outside them. */
export function evaluatePoints(points: ArrangementAutomationPoint[], offset: number): number {
  if (points.length === 0) return 0.5;
  if (offset <= points[0].offset) return points[0].value;
  const last = points[points.length - 1];
  if (offset >= last.offset) return last.value;
  let i = 0;
  while (i + 1 < points.length && points[i + 1].offset <= offset) i++;
  const a = points[i];
  const b = points[i + 1];
  const span = b.offset - a.offset;
  if (span <= 0) return b.value;
  return a.value + (b.value - a.value) * automationTensionShape((offset - a.offset) / span, a.tension);
}

function clamp01(v: number): number {
  return Math.max(0, Math.min(1, v));
}

function sorted(points: ArrangementAutomationPoint[]): ArrangementAutomationPoint[] {
  return [...points].sort((x, y) => x.offset - y.offset);
}

/**
 * A clip's points after its frame changes: it used to start at `oldStart`,
 * now starts at `newStart` and lasts `newLength`. Points keep their song
 * position; any that fall outside are cut, with a point on the edge
 * carrying the curve's value there, so what stays in the clip sounds the
 * same.
 */
export function reframePoints(
  points: ArrangementAutomationPoint[],
  oldStart: number,
  newStart: number,
  newLength: number
): ArrangementAutomationPoint[] {
  const shift = oldStart - newStart;
  const moved = points.map((p) => ({ ...p, offset: p.offset + shift }));
  const at = (offset: number) => evaluatePoints(moved, offset);
  const inside = moved.filter((p) => p.offset >= -EPS && p.offset <= newLength + EPS);
  const result = inside.map((p) => ({ ...p, offset: Math.max(0, Math.min(newLength, p.offset)) }));

  const cutBefore = moved.some((p) => p.offset < -EPS);
  const cutAfter = moved.some((p) => p.offset > newLength + EPS);
  if (cutBefore && !result.some((p) => p.offset <= EPS)) {
    // The edge point keeps the bend of the segment it starts inside.
    const before = [...moved].reverse().find((p) => p.offset < -EPS);
    result.unshift({ offset: 0, value: at(0), tension: before?.tension ?? 0 });
  }
  if (cutAfter && !result.some((p) => p.offset >= newLength - EPS)) result.push({ offset: newLength, value: at(newLength), tension: 0 });
  if (result.length === 0) result.push({ offset: 0, value: at(0), tension: 0 });
  return sorted(result);
}

/** Adds a point on the curve's line at `offset` with `value`. Null when full or on top of another point. */
export function addPoint(points: ArrangementAutomationPoint[], offset: number, value: number): { points: ArrangementAutomationPoint[]; index: number } | null {
  if (points.length >= MAX_POINTS_PER_CLIP) return null;
  if (points.some((p) => Math.abs(p.offset - offset) < EPS)) return null;
  // The new point inherits the bend of the segment it splits, so the
  // left half keeps its shape roughly as drawn.
  let tension = 0;
  for (const p of points) if (p.offset < offset) tension = p.tension;
  const next = sorted([...points.map((p) => ({ ...p })), { offset, value: clamp01(value), tension }]);
  return { points: next, index: next.findIndex((p) => Math.abs(p.offset - offset) < EPS) };
}

/** Drags point `index`: it stays between its neighbours, inside the clip, value in [0, 1]. */
export function movePoint(points: ArrangementAutomationPoint[], index: number, offset: number, value: number, length: number): ArrangementAutomationPoint[] {
  const next = points.map((p) => ({ ...p }));
  const p = next[index];
  if (!p) return points;
  const lo = index > 0 ? next[index - 1].offset : 0;
  const hi = index < next.length - 1 ? next[index + 1].offset : length;
  p.offset = Math.max(lo, Math.min(hi, offset));
  p.value = clamp01(value);
  return next;
}

/**
 * Drags a selection of points together by the same offset and value delta.
 * The delta is clamped so every selected point stays between its nearest
 * unselected neighbours, inside the clip, value in [0, 1]: the selection
 * moves as one rigid shape and never reorders against the rest.
 */
export function movePoints(
  points: ArrangementAutomationPoint[],
  indices: ReadonlySet<number>,
  dOffset: number,
  dValue: number,
  length: number
): ArrangementAutomationPoint[] {
  if (indices.size === 0) return points;
  let lo = -Infinity;
  let hi = Infinity;
  let vlo = -Infinity;
  let vhi = Infinity;
  for (const i of indices) {
    const p = points[i];
    if (!p) continue;
    let left = 0;
    for (let j = i - 1; j >= 0; j--) if (!indices.has(j)) { left = points[j].offset; break; }
    let right = length;
    for (let j = i + 1; j < points.length; j++) if (!indices.has(j)) { right = points[j].offset; break; }
    lo = Math.max(lo, left - p.offset);
    hi = Math.min(hi, right - p.offset);
    vlo = Math.max(vlo, -p.value);
    vhi = Math.min(vhi, 1 - p.value);
  }
  const d = Math.max(lo, Math.min(hi, dOffset));
  const dv = Math.max(vlo, Math.min(vhi, dValue));
  return points.map((p, i) => (indices.has(i) ? { ...p, offset: p.offset + d, value: clamp01(p.value + dv) } : { ...p }));
}

/** Removes every selected point. One always stays: a clip always has a value. */
export function deletePoints(points: ArrangementAutomationPoint[], indices: ReadonlySet<number>): ArrangementAutomationPoint[] {
  const kept = points.filter((_, i) => !indices.has(i));
  if (kept.length === points.length) return points;
  if (kept.length === 0) return points.slice(0, 1).map((p) => ({ ...p }));
  return kept;
}

/** Shift+click on a point removes it. The last point stays: a clip always has a value. */
export function deletePoint(points: ArrangementAutomationPoint[], index: number): ArrangementAutomationPoint[] {
  if (points.length <= 1 || index < 0 || index >= points.length) return points;
  return points.filter((_, i) => i !== index);
}

export function setPointTension(points: ArrangementAutomationPoint[], index: number, tension: number): ArrangementAutomationPoint[] {
  const next = points.map((p) => ({ ...p }));
  if (next[index]) next[index].tension = Math.max(-1, Math.min(1, tension));
  return next;
}

/**
 * Paints [start, end) beats of a clip `length` long as a flat step at
 * `value`: every point inside goes, replaced by one at `start` and one
 * just before `end` (on `end` itself at the clip end, where the curve
 * holds anyway). Keeper points, added only where no point already sits,
 * pin the old curve's value at both edges, so unpainted curve on either
 * side keeps its shape. Null when the result would pass
 * MAX_POINTS_PER_CLIP, so a stroke skips that cell.
 */
export function paintStep(
  points: ArrangementAutomationPoint[],
  start: number,
  end: number,
  value: number,
  length: number
): ArrangementAutomationPoint[] | null {
  const gap = PAINT_STEP_GAP_BEATS;
  if (end - start <= gap) return points;
  const atClipEnd = end >= length - EPS;
  const v = clamp01(value);

  const keepers: ArrangementAutomationPoint[] = [];
  if (!atClipEnd && !points.some((p) => Math.abs(p.offset - end) < EPS)) {
    let tension = 0;
    for (const p of points) if (p.offset < end) tension = p.tension;
    keepers.push({ offset: end, value: evaluatePoints(points, end), tension });
  }
  const leftAt = start - gap;
  if (leftAt > EPS && !points.some((p) => p.offset >= leftAt - gap / 2 && p.offset < start - EPS)) {
    keepers.push({ offset: leftAt, value: evaluatePoints(points, leftAt), tension: 0 });
  }

  const outside = points.filter((p) => p.offset < start - EPS || (!atClipEnd && p.offset >= end - EPS));
  const step: ArrangementAutomationPoint[] = [
    { offset: start, value: v, tension: 0 },
    { offset: atClipEnd ? length : end - gap, value: v, tension: 0 },
  ];

  const next = sorted([...outside.map((p) => ({ ...p })), ...keepers, ...step]);
  return next.length > MAX_POINTS_PER_CLIP ? null : next;
}

/** A flat line at `value` over the whole clip: "Flatten" in the clip menu. */
export function flatPoints(length: number, value: number): ArrangementAutomationPoint[] {
  return [
    { offset: 0, value: clamp01(value), tension: 0 },
    { offset: length, value: clamp01(value), tension: 0 },
  ];
}

/** "Invert Y": upside down, value v becomes 1 - v. The same tension mirrors the bend exactly. */
export function invertPointsY(points: ArrangementAutomationPoint[]): ArrangementAutomationPoint[] {
  return points.map((p) => ({ ...p, value: 1 - p.value }));
}

/**
 * "Invert X": back to front over a clip `length` beats long, offset o
 * becomes length - o. A segment's tension lives on its left point, so
 * each reversed segment takes the negated tension of the one it mirrors:
 * shape(-c) run forwards is shape(c) run backwards.
 */
export function invertPointsX(points: ArrangementAutomationPoint[], length: number): ArrangementAutomationPoint[] {
  const src = sorted(points);
  const n = src.length;
  return src.map((_, j) => {
    const p = src[n - 1 - j];
    const seg = n - 2 - j;
    return { offset: Math.max(0, Math.min(length, length - p.offset)), value: p.value, tension: seg >= 0 ? -src[seg].tension : 0 };
  });
}

/**
 * An SVG path through the curve over [0, length] beats, drawn `w` by `h`
 * px with value 1 at the top. Bent segments are sampled; straight ones
 * are a single line.
 */
export function curvePath(points: ArrangementAutomationPoint[], length: number, w: number, h: number): string {
  if (points.length === 0 || length <= 0) return "";
  const x = (offset: number) => (offset / length) * w;
  const y = (value: number) => (1 - value) * h;
  const parts = [`M0,${y(points[0].value).toFixed(2)}`];
  if (points[0].offset > 0) parts.push(`L${x(points[0].offset).toFixed(2)},${y(points[0].value).toFixed(2)}`);
  for (let i = 0; i + 1 < points.length; i++) {
    const a = points[i];
    const b = points[i + 1];
    if (Math.abs(a.tension) < 1e-3 || a.value === b.value) {
      parts.push(`L${x(b.offset).toFixed(2)},${y(b.value).toFixed(2)}`);
      continue;
    }
    const steps = Math.max(4, Math.min(48, Math.ceil(x(b.offset) - x(a.offset)) / 3));
    for (let s = 1; s <= steps; s++) {
      const t = s / steps;
      const v = a.value + (b.value - a.value) * automationTensionShape(t, a.tension);
      parts.push(`L${x(a.offset + (b.offset - a.offset) * t).toFixed(2)},${y(v).toFixed(2)}`);
    }
  }
  const last = points[points.length - 1];
  parts.push(`L${w.toFixed(2)},${y(last.value).toFixed(2)}`);
  return parts.join(" ");
}
