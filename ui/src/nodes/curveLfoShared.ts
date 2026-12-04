/**
 * Shared curve math for the CurveLfo node — reused by CurveLfoNode.tsx
 * (the compact preview), CurveLfoEditor.tsx (the draggable canvas) and
 * Oscillator's Custom waveform, so the renderers can never drift into
 * subtly different curve shapes.
 *
 * The bend is the arrangement automation lanes' own exponential tension
 * (arrangement/automationMath.ts automationTensionShape), not a Bezier:
 * value = y0 + (y1 - y0) * shape(t, curve). evaluateCurve/locateSegment
 * duplicate Source/Nodes/CurveLfoProcessor.cpp exactly (AGENTS.md gotcha
 * #8): keep them in step.
 */
import type { CurveLfoPoint } from "@/types";
import { automationTensionShape } from "@/arrangement/automationMath";

// Mirrors Source/Nodes/CurveLfoProcessor.h's own maxPoints exactly.
export const MAX_POINTS = 256;
export const MIN_POINTS = 2;

function wrap01(phase: number): number {
  return phase - Math.floor(phase);
}

// Locates which segment a given phase falls in (see CurveLfoProcessor.h's
// "closing the loop" DESIGN NOTE for why a phase before the first point
// belongs to the CLOSING segment, searched as phase+1 against that
// segment's own shifted x-range) and returns its endpoints plus the linear
// interpolation fraction `t` — exactly what both evaluateCurve (below) and
// CurveLfoEditor's own tension-drag solve need. Returns null only for an
// empty/single-point list, which has no segment to locate.
export function locateSegment(
  points: CurveLfoPoint[],
  phase: number
): { index: number; t: number; x0: number; x1: number; y0: number; y1: number; curve: number } | null {
  if (points.length < 2) return null;

  const p = wrap01(phase);
  const firstX = points[0].x;
  const searchPhase = p < firstX ? p + 1 : p;

  for (let i = 0; i < points.length; i++) {
    const p0 = points[i];
    const isLast = i === points.length - 1;
    const p1 = isLast ? points[0] : points[i + 1];
    const x0 = p0.x;
    const x1 = isLast ? p1.x + 1 : p1.x;

    if (searchPhase < x1 || isLast) {
      const span = Math.max(1e-6, x1 - x0);
      const t = Math.min(1, Math.max(0, (searchPhase - x0) / span));
      return { index: i, t, x0, x1, y0: p0.y, y1: p1.y, curve: p0.curve };
    }
  }
  return null; // unreachable in practice, mirrors evaluateCurve's own defensive fallback
}

// The drawn curve's value at a given phase, see this file's header for the
// bend.
export function evaluateCurve(points: CurveLfoPoint[], phase: number): number {
  if (points.length === 0) return 0;
  if (points.length === 1) return points[0].y;

  const seg = locateSegment(points, phase);
  if (!seg) return 0;
  return seg.y0 + (seg.y1 - seg.y0) * automationTensionShape(seg.t, seg.curve);
}

// The curve as One Shot plays it: no closing segment, so it holds the first
// point's y before it and the last point's y after it. Mirrors
// CurveLfoProcessor.cpp's evaluateOneShotCurve exactly.
export function evaluateOneShotCurve(points: CurveLfoPoint[], phase: number): number {
  if (points.length === 0) return 0;
  if (phase <= points[0].x) return points[0].y;
  const last = points[points.length - 1];
  if (phase >= last.x) return last.y;
  return evaluateCurve(points, phase);
}

// Vertical screen travel for a full bend, same feel as the lanes' handle.
export const BEND_DRAG_PX = 80;

// A bend drag: dragging up always bows the segment up, whichever way it
// runs, like an automation lane's handle. `dyPx` is screen pixels, down
// positive.
export function bendTension(startTension: number, y0: number, y1: number, dyPx: number): number {
  const direction = y1 >= y0 ? 1 : -1;
  return Math.max(-1, Math.min(1, startTension - (dyPx / BEND_DRAG_PX) * direction));
}

// The tension bowing a segment up (positive `amount`) or down, whichever
// way the segment runs. Backs the "Curve Up/Down" menu presets.
export function bowTension(y0: number, y1: number, amount: number): number {
  return y1 >= y0 ? amount : -amount;
}

// AudioLoopEditor's clip fades still bend with a quadratic Bezier (their
// own C++ math in AudioLoopProcessor), so this inverse stays here for them:
// the tension that makes that Bezier pass through `targetValue` at `t`.
// `t` is clamped away from 0/1 so a drag next to an endpoint cannot
// explode. Not used by the CurveLfo/Oscillator curve any more.
export function solveTensionForValue(t: number, y0: number, y1: number, targetValue: number): number {
  const tt = Math.min(0.95, Math.max(0.05, t));
  const oneMinusT = 1 - tt;
  const denom = 2 * tt * oneMinusT;
  const controlY = (targetValue - oneMinusT * oneMinusT * y0 - tt * tt * y1) / denom;
  return controlY - (y0 + y1) / 2;
}

// An SVG path through the curve over one cycle, `width` by `height` px,
// value +1 at the top. `margin` keeps a full-amplitude point off the
// stroke edge. Bent segments are sampled, straight ones are one line, the
// same recipe as the automation lanes' curvePath. The closing segment ends
// past `width`; the viewBox clips it. `oneShot` draws the curve as One Shot
// plays it instead: flat holds in place of the closing segment.
export function curvePathD(
  points: CurveLfoPoint[],
  width: number,
  height: number,
  margin: number,
  oneShot = false
): string {
  if (points.length === 0) return "";

  const amp = height / 2 - margin;
  const mid = height / 2;
  const px = (x: number) => (x * width).toFixed(1);
  const py = (y: number) => (mid - y * amp).toFixed(1);

  if (points.length === 1) return `M0,${py(points[0].y)} L${width},${py(points[0].y)}`;

  if (oneShot) {
    const first = points[0];
    const last = points[points.length - 1];
    const parts: string[] = [`M0,${py(first.y)}`];
    if (first.x > 0) parts.push(`L${px(first.x)},${py(first.y)}`);
    for (let i = 0; i < points.length - 1; i++) {
      const p0 = points[i];
      const p1 = points[i + 1];
      segmentParts(parts, p0.x, p0.y, p1.x, p1.y, p0.curve, width, px, py, p0.x);
    }
    parts.push(`L${width},${py(last.y)}`);
    return parts.join(" ");
  }

  // Starts at x=0 even when the first point sits later: the closing
  // segment's tail is drawn there.
  const parts: string[] = [];
  const firstX = points[0].x;
  if (firstX > 0) {
    parts.push(`M0,${py(evaluateCurve(points, 0))}`);
    const last = points[points.length - 1];
    segmentParts(parts, last.x - 1, last.y, firstX, points[0].y, last.curve, width, px, py, 0);
  } else {
    parts.push(`M${px(firstX)},${py(points[0].y)}`);
  }
  for (let i = 0; i < points.length; i++) {
    const p0 = points[i];
    const isLast = i === points.length - 1;
    const p1 = isLast ? points[0] : points[i + 1];
    segmentParts(parts, p0.x, p0.y, isLast ? p1.x + 1 : p1.x, p1.y, p0.curve, width, px, py, p0.x);
  }
  return parts.join(" ");
}

function segmentParts(
  parts: string[],
  x0: number,
  y0: number,
  x1: number,
  y1: number,
  tension: number,
  width: number,
  px: (x: number) => string,
  py: (y: number) => string,
  fromX: number
) {
  if (Math.abs(tension) < 1e-3 || y0 === y1) {
    parts.push(`L${px(x1)},${py(y1)}`);
    return;
  }
  const steps = Math.max(6, Math.min(64, Math.ceil(((x1 - x0) * width) / 3)));
  for (let s = 1; s <= steps; s++) {
    const t = s / steps;
    const x = x0 + (x1 - x0) * t;
    if (x < fromX) continue;
    parts.push(`L${px(x)},${py(y0 + (y1 - y0) * automationTensionShape(t, tension))}`);
  }
}

// The area under `curvePathD`'s line down to the canvas bottom, like an
// automation clip's fill.
export function curveAreaD(line: string, width: number, height: number): string {
  if (!line) return "";
  return `${line} L${width},${height} L0,${height} Z`;
}

// The node's output stage after the table read: Unipolar, then Amount and
// Offset with the port's clamp. Mirrors CurveLfoProcessor.h's "output
// stage" DESIGN NOTE, minus Delay/Rise (a time envelope, not a shape) and
// Slew (a filter, not a shape).
export interface CurveOutputStage {
  unipolar: boolean;
  amount: number;
  offset: number;
}

export const IDENTITY_OUTPUT_STAGE: CurveOutputStage = { unipolar: false, amount: 1, offset: 0 };

export function applyOutputStage(value: number, stage: CurveOutputStage, gain = 1): number {
  const shaped = stage.unipolar ? (value + 1) / 2 : value;
  return Math.max(-1, Math.min(1, shaped * gain * stage.amount + stage.offset));
}

export function isIdentityStage(stage: CurveOutputStage): boolean {
  return !stage.unipolar && stage.amount === 1 && stage.offset === 0;
}

// The curve as the node outputs it, one sample per `step` px. Used where
// the output stage applies: a clamp can bend a straight segment, so the
// point-to-point recipe of curvePathD would draw it wrong.
export function outputPathD(
  points: CurveLfoPoint[],
  width: number,
  height: number,
  margin: number,
  oneShot: boolean,
  stage: CurveOutputStage,
  step = 2
): string {
  if (points.length === 0) return "";
  const amp = height / 2 - margin;
  const mid = height / 2;
  const parts: string[] = [];
  for (let px = 0; px <= width; px += step) {
    const phase = Math.min(px / width, oneShot ? 1 : 0.999999);
    const raw = oneShot ? evaluateOneShotCurve(points, phase) : evaluateCurve(points, phase);
    const y = mid - applyOutputStage(raw, stage) * amp;
    parts.push(`${px === 0 ? "M" : "L"}${px.toFixed(1)},${y.toFixed(1)}`);
  }
  return parts.join(" ");
}

// A fresh curve's default shape — mirrors CurveLfoProcessor's own
// constructor default (see that file's comment) exactly, so a node created
// without ever round-tripping through the backend (e.g. a test fixture)
// still has something sane to render.
export const DEFAULT_CURVE: CurveLfoPoint[] = [
  { x: 0, y: 0, curve: 0 },
  { x: 0.5, y: 1, curve: 0 },
];
