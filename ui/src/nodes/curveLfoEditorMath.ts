/**
 * Pure geometry and curve transforms for CurveLfoEditor.tsx.
 */
import { evaluateCurve, locateSegment, MAX_POINTS } from "@/nodes/curveLfoShared";
import type { CurveLfoPoint } from "@/types";
import { formatSignedFixed } from "@/lib/format";
import { clamp } from "@/lib/math";

export const WIDTH = 640;
export const HEIGHT = 280;
export const MARGIN = 16; // keeps full-amplitude points off the stroke
const AMP = HEIGHT / 2 - MARGIN;
export const MID = HEIGHT / 2;

// Grid is a division count across the cycle.
// T and D scale by 3/2 and 2/3.
// Fractional counts are fine.
export const GRID_DIVISION_OPTIONS: { label: string; divisions: number }[] = [
  { label: "Off", divisions: 0 },
  { label: "1", divisions: 1 },
  { label: "2", divisions: 2 },
  { label: "3", divisions: 3 },
  { label: "4", divisions: 4 },
  { label: "6", divisions: 6 },
  { label: "8", divisions: 8 },
  { label: "8T", divisions: (8 * 3) / 2 },
  { label: "8D", divisions: (8 * 2) / 3 },
  { label: "12", divisions: 12 },
  { label: "16", divisions: 16 },
  { label: "16T", divisions: (16 * 3) / 2 },
  { label: "16D", divisions: (16 * 2) / 3 },
  { label: "24", divisions: 24 },
  { label: "32", divisions: 32 },
  { label: "32T", divisions: (32 * 3) / 2 },
  { label: "32D", divisions: (32 * 2) / 3 },
  { label: "64", divisions: 64 },
];
export const DEFAULT_GRID_LABEL = "4";

export function divisionsForGrid(label: string): number {
  return (GRID_DIVISION_OPTIONS.find((o) => o.label === label) ?? GRID_DIVISION_OPTIONS[4]).divisions;
}

export const POINT_X_EPSILON = 0.004; // dragged points never share a neighbour's x

// Vertical grab range around the line.
export const SEGMENT_HIT_TOLERANCE_PX = 16;
// Drag versus click.
export const MOVE_THRESHOLD_PX = 3;

export function yToPixel(y: number): number {
  return MID - y * AMP;
}
export function pixelToY(py: number): number {
  return clamp((MID - py) / AMP, -1, 1);
}
export function pixelToPhase(px: number): number {
  return clamp(px / WIDTH, 0, 0.999);
}

export function gridLineFractionsFor(divisions: number): number[] {
  if (divisions <= 0) return [];
  const step = 1 / divisions;
  const result: number[] = [];
  for (let f = step; f < 0.999; f += step) result.push(f);
  return result;
}
export function snapPhase(phase: number, divisions: number): number {
  if (divisions <= 0) return phase;
  const step = 1 / divisions;
  return clamp(Math.round(phase / step) * step, 0, 1 - POINT_X_EPSILON);
}
export function snapValue(y: number, divisions: number): number {
  if (divisions <= 0) return y;
  const step = 2 / divisions;
  return clamp(Math.round(y / step) * step, -1, 1);
}

// Keeps x strictly between the neighbours.
export function clampNeighborX(pts: CurveLfoPoint[], idx: number, v: number): number {
  if (idx === 0) return 0; // pinned
  const left = pts[idx - 1].x + POINT_X_EPSILON;
  const right = idx === pts.length - 1 ? 1 - POINT_X_EPSILON : pts[idx + 1].x - POINT_X_EPSILON;
  return clamp(v, left, Math.max(left, right));
}

// Midpoint evaluated on the curve itself.
export function segmentMidpoint(pts: CurveLfoPoint[], index: number): { phase: number; value: number } {
  const n = pts.length;
  const p0 = pts[index];
  const isLast = index === n - 1;
  const p1 = isLast ? pts[0] : pts[index + 1];
  const x1 = isLast ? p1.x + 1 : p1.x;
  const midPhase = (p0.x + x1) / 2;
  return { phase: midPhase, value: evaluateCurve(pts, midPhase) };
}

// Link Ends enforcement. Point 0 wins.
// Live endpoint drags follow the held one instead.
export function withLinkedEndpoints(pts: CurveLfoPoint[], linked: boolean): CurveLfoPoint[] {
  if (!linked || pts.length < 2) return pts;
  const last = pts.length - 1;
  if (pts[last].y === pts[0].y) return pts;
  const next = pts.map((p) => ({ ...p }));
  next[last] = { ...next[last], y: next[0].y };
  return next;
}

// Negating y keeps tension unchanged.
export function flipVertical(pts: CurveLfoPoint[]): CurveLfoPoint[] {
  return pts.map((p) => ({ ...p, y: -p.y }));
}

// Time reversal: each point takes its predecessor's
// tension, negated. Point 0 stays at x=0.
export function flipHorizontal(pts: CurveLfoPoint[]): CurveLfoPoint[] {
  const n = pts.length;
  if (n < 2) return pts;
  const mirrored = pts.map((p, i) => ({
    x: p.x === 0 ? 0 : clamp(1 - p.x, POINT_X_EPSILON, 1 - POINT_X_EPSILON),
    y: p.y,
    curve: -pts[(i - 1 + n) % n].curve,
  }));
  return mirrored.sort((a, b) => a.x - b.x);
}

export function linearizeAll(pts: CurveLfoPoint[]): CurveLfoPoint[] {
  return pts.map((p) => ({ ...p, curve: 0 }));
}

// Paints one grid cell as a flat step.
// Keeper points preserve the neighbouring shape.
// Null if it would exceed MAX_POINTS.
export function paintCell(
  pts: CurveLfoPoint[],
  cell: number,
  divisions: number,
  value: number
): CurveLfoPoint[] | null {
  const start = cell / divisions;
  if (start >= 1 - POINT_X_EPSILON) return pts;
  const end = Math.min(1, (cell + 1) / divisions);
  const stepEnd = end - POINT_X_EPSILON;

  const keepers: CurveLfoPoint[] = [];
  if (end < 1 - POINT_X_EPSILON && !pts.some((p) => Math.abs(p.x - end) < POINT_X_EPSILON)) {
    keepers.push({ x: end, y: evaluateCurve(pts, end), curve: locateSegment(pts, end)?.curve ?? 0 });
  }
  const leftX = start - POINT_X_EPSILON;
  if (start > 0 && !pts.some((p) => p.x >= leftX - POINT_X_EPSILON / 2 && p.x < start)) {
    keepers.push({ x: leftX, y: evaluateCurve(pts, leftX), curve: 0 });
  }

  const tiny = 1e-9;
  const outside = pts.filter((p) => p.x < start - tiny || p.x >= end - tiny);
  const step: CurveLfoPoint[] = [{ x: start, y: value, curve: 0 }];
  if (stepEnd > start + POINT_X_EPSILON / 2) step.push({ x: stepEnd, y: value, curve: 0 });

  const next = [...outside, ...keepers, ...step].sort((a, b) => a.x - b.x);
  return next.length > MAX_POINTS ? null : next;
}

// Each call returns a fresh array.
function factorySine(): CurveLfoPoint[] {
  // c = 0.2938 puts quarter midpoints on the sine.
  const c = 0.2938;
  return [
    { x: 0, y: 0, curve: c },
    { x: 0.25, y: 1, curve: -c },
    { x: 0.5, y: 0, curve: c },
    { x: 0.75, y: -1, curve: -c },
  ];
}
function factoryTriangle(): CurveLfoPoint[] {
  return [
    { x: 0, y: -1, curve: 0 },
    { x: 0.5, y: 1, curve: 0 },
  ];
}
function factorySquare(): CurveLfoPoint[] {
  return [
    { x: 0, y: 1, curve: 0 },
    { x: 0.49, y: 1, curve: 0 },
    { x: 0.5, y: -1, curve: 0 },
    { x: 0.99, y: -1, curve: 0 },
  ];
}
function factorySawUp(): CurveLfoPoint[] {
  return [
    { x: 0, y: -1, curve: 0 },
    { x: 0.99, y: 1, curve: 0 },
  ];
}
function factorySawDown(): CurveLfoPoint[] {
  return [
    { x: 0, y: 1, curve: 0 },
    { x: 0.99, y: -1, curve: 0 },
  ];
}
function factoryRandom(): CurveLfoPoint[] {
  const steps = 8;
  const points: CurveLfoPoint[] = [];
  for (let i = 0; i < steps; i++) {
    const v = Math.random() * 2 - 1;
    points.push({ x: i / steps, y: v, curve: 0 }, { x: (i + 1) / steps - 0.005, y: v, curve: 0 });
  }
  return points;
}
export const FACTORY_SHAPES: { label: string; build: () => CurveLfoPoint[] }[] = [
  { label: "Sine", build: factorySine },
  { label: "Triangle", build: factoryTriangle },
  { label: "Square", build: factorySquare },
  { label: "Saw Up", build: factorySawUp },
  { label: "Saw Down", build: factorySawDown },
  { label: "Random (S&H)", build: factoryRandom },
];

export const SCALE_Y_PRESETS = [
  { label: "Scale Y ×0.5", factor: 0.5 },
  { label: "Scale Y ×1.5", factor: 1.5 },
  { label: "Scale Y ×2", factor: 2 },
];

export function signed(v: number): string {
  return formatSignedFixed(v, 2);
}
// "25.0% · +0.50".
export function formatPointReadout(p: CurveLfoPoint): string {
  return `${(p.x * 100).toFixed(1)}% · ${signed(p.y)}`;
}
export function formatBendReadout(tension: number): string {
  return Math.abs(tension) < 1e-3 ? "Linear" : `Bend ${signed(tension)}`;
}
