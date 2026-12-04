/**
 * Edge-path geometry for the Signal Field background (SignalField.tsx).
 *
 * Reuses `getBezierPath` — the exact function LevelEdge.tsx's own wire
 * glow calls — so the field's flow lines trace the SAME curve the real
 * SVG wire renders, not an approximation. `getBezierPath` only returns an
 * SVG path string though (built for `<path d=... />`, not a WebGL vertex
 * buffer), so `bezierControlPointsFromPath` parses the four control
 * points back out of it, and `sampleCubicBezier` re-samples that cubic
 * into the handful of straight-line segments the shader actually wants
 * (see shader.ts's own comment on why per-pixel distance-to-segment needs
 * segments, not a curve).
 */
import { getBezierPath, type Position } from "@xyflow/react";

export interface Point {
  x: number;
  y: number;
}

// Matches getBezierPath's own always-cubic output: "M sx,sy C c1x,c1y c2x,c2y ex,ey".
const BEZIER_PATH_RE =
  /^M\s*(-?[\d.]+),(-?[\d.]+)\s*C\s*(-?[\d.]+),(-?[\d.]+)\s+(-?[\d.]+),(-?[\d.]+)\s+(-?[\d.]+),(-?[\d.]+)/;

export function bezierControlPointsFromPath(
  sourceX: number,
  sourceY: number,
  sourcePosition: Position,
  targetX: number,
  targetY: number,
  targetPosition: Position,
): [Point, Point, Point, Point] | null {
  const [path] = getBezierPath({ sourceX, sourceY, sourcePosition, targetX, targetY, targetPosition });
  const match = BEZIER_PATH_RE.exec(path);
  if (!match) return null;

  const n = match.slice(1, 9).map(Number);
  return [
    { x: n[0], y: n[1] },
    { x: n[2], y: n[3] },
    { x: n[4], y: n[5] },
    { x: n[6], y: n[7] },
  ];
}

// Chord count per edge. Was 6, bumped to 14: the fluid-dye shader
// (shader.ts) now keeps only the nearest chord per edge (per-edge dedup,
// added to stop long wires beading), so the plume centerline is the chord
// POLYLINE, not the true bezier. At 6 chords the secants cut visibly
// inside a bend and the dye sat off-centre from the rendered SVG wire; 14
// hugs the curve within ~1px at typical zoom. Chord-deviation falls as
// ~1/n^2, and a far chord costs only one distance test + reject in the
// shader loop, so the extra chords are cheap - see shader.ts's cost note
// and MAX_SEGMENTS (raised to 2048 to keep the per-edge headroom).
export const BEZIER_SAMPLE_STEPS = 14;

export function sampleCubicBezier(p0: Point, p1: Point, p2: Point, p3: Point, steps: number): Point[] {
  const points: Point[] = [];
  for (let i = 0; i <= steps; i++) {
    const t = i / steps;
    const mt = 1 - t;
    const a = mt * mt * mt;
    const b = 3 * mt * mt * t;
    const c = 3 * mt * t * t;
    const d = t * t * t;
    points.push({
      x: a * p0.x + b * p1.x + c * p2.x + d * p3.x,
      y: a * p0.y + b * p1.y + c * p2.y + d * p3.y,
    });
  }
  return points;
}

// Running arc-length at each sampled point, measured from the curve's own
// start (index 0 is always 0). The shader's traveling-brightness wave needs
// this rather than each chord's own local 0..length range - without it, the
// wave's phase resets at every one of the handful of chords sampled per
// edge, so a short edge (short chords) barely completes one cycle per chord
// while a long edge (long chords) completes several, making the same
// FLOW_SPATIAL_FREQUENCY look like a different packet spacing depending on
// edge length. Feeding the shader a true cumulative distance instead keeps
// the spacing between packets constant regardless of edge or chord length.
export function cumulativeArcLengths(points: Point[]): number[] {
  const result: number[] = [0];
  for (let i = 1; i < points.length; i++) {
    const dx = points[i].x - points[i - 1].x;
    const dy = points[i].y - points[i - 1].y;
    result.push(result[i - 1] + Math.hypot(dx, dy));
  }
  return result;
}
