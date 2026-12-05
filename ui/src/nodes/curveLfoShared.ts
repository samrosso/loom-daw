/**
 * Curve math shared by all CurveLfo renderers and Oscillator.
 * The bend is the automation lanes' exponential tension.
 * evaluateCurve and locateSegment duplicate CurveLfoProcessor.cpp.
 * Keep them in step, AGENTS.md gotcha 8.
 */
import type { CurveLfoPoint } from "@/types";
import { automationTensionShape } from "@/arrangement/automationMath";

// Mirrors CurveLfoProcessor::maxPoints.
export const MAX_POINTS = 256;
export const MIN_POINTS = 2;

function wrap01(phase: number): number {
  return phase - Math.floor(phase);
}

// Segment and `t` for a phase.
// Phases before point 0 belong to the closing segment.
// Null only with fewer than two points.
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
  return null; // unreachable, mirrors evaluateCurve's fallback
}

// Curve value at a phase.
export function evaluateCurve(points: CurveLfoPoint[], phase: number): number {
  if (points.length === 0) return 0;
  if (points.length === 1) return points[0].y;

  const seg = locateSegment(points, phase);
  if (!seg) return 0;
  return seg.y0 + (seg.y1 - seg.y0) * automationTensionShape(seg.t, seg.curve);
}

// One Shot: flat holds, no closing segment.
// Mirrors evaluateOneShotCurve in CurveLfoProcessor.cpp.
export function evaluateOneShotCurve(points: CurveLfoPoint[], phase: number): number {
  if (points.length === 0) return 0;
  if (phase <= points[0].x) return points[0].y;
  const last = points[points.length - 1];
  if (phase >= last.x) return last.y;
  return evaluateCurve(points, phase);
}

// Screen travel for a full bend.
export const BEND_DRAG_PX = 80;

// Dragging up bows up. `dyPx` is down-positive.
export function bendTension(startTension: number, y0: number, y1: number, dyPx: number): number {
  const direction = y1 >= y0 ? 1 : -1;
  return Math.max(-1, Math.min(1, startTension - (dyPx / BEND_DRAG_PX) * direction));
}

// Positive `amount` bows up, negative down.
export function bowTension(y0: number, y1: number, amount: number): number {
  return y1 >= y0 ? amount : -amount;
}

// For AudioLoopEditor fades, still quadratic Bezier.
// Tension through `targetValue` at `t`, clamped from ends.
export function solveTensionForValue(t: number, y0: number, y1: number, targetValue: number): number {
  const tt = Math.min(0.95, Math.max(0.05, t));
  const oneMinusT = 1 - tt;
  const denom = 2 * tt * oneMinusT;
  const controlY = (targetValue - oneMinusT * oneMinusT * y0 - tt * tt * y1) / denom;
  return controlY - (y0 + y1) / 2;
}

// SVG path over one cycle, +1 at top.
// The closing segment overshoots; the viewBox clips it.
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

  // The closing segment's tail starts at x=0.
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

// Fill area under the line.
export function curveAreaD(line: string, width: number, height: number): string {
  if (!line) return "";
  return `${line} L${width},${height} L0,${height} Z`;
}

// Output stage, minus Delay/Rise and Slew.
// See CurveLfoProcessor.h's "output stage" DESIGN NOTE.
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

// Sampled output, since clamping bends straight segments.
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

// Mirrors CurveLfoProcessor's constructor default.
export const DEFAULT_CURVE: CurveLfoPoint[] = [
  { x: 0, y: 0, curve: 0 },
  { x: 0.5, y: 1, curve: 0 },
];
