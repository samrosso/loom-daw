/**
 * Edge geometry for the Signal Field.
 * Uses getBezierPath so it traces LevelEdge's exact curve.
 * Control points are parsed from the SVG path.
 * They are resampled into chords for the shader.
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

// Chords per edge. The shader draws the chord polyline.
// At 6 chords the dye visibly cut inside bends.
// 14 stays within about 1px. Extra chords are cheap.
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

// Cumulative arc length at each point.
// Keeps wave spacing constant across chord and edge lengths.
export function cumulativeArcLengths(points: Point[]): number[] {
  const result: number[] = [0];
  for (let i = 1; i < points.length; i++) {
    const dx = points[i].x - points[i - 1].x;
    const dy = points[i].y - points[i - 1].y;
    result.push(result[i - 1] + Math.hypot(dx, dy));
  }
  return result;
}
