/**
 * Saturation constants shared by node and editor.
 * Mirrors SaturationProcessor.h by hand, AGENTS.md gotcha 8.
 * No shaper math here; curves come from backend.
 */
import type { CurveLfoPoint } from "@/types";

// SaturationProcessor::Mode, in declaration order.
export const MODE_LABELS = ["Soft", "Hard", "Tube", "Fuzz", "Fold", "Sine Fold", "Rectify", "Crush", "Custom"] as const;
export const MODE_CUSTOM = 8;

export const PARAM = {
  modeA: 1,
  modeB: 2,
  morph: 3,
  drive: 4,
  shapeA: 5,
  shapeB: 6,
  bias: 7,
  inputGain: 8,
  outputGain: 9,
  mix: 10,
  autoGain: 11,
  tone: 12,
  emphasis: 13,
  emphasisFreq: 14,
  lowKeep: 15,
  stereoMode: 16,
  spread: 17,
  dynamics: 18,
  response: 19,
  sag: 20,
  gate: 21,
  feedback: 22,
  feedbackTone: 23,
  crushRate: 24,
  oversampling: 25,
  osFilter: 26,
} as const;

// SaturationProcessor::defaultCustomCurve().
export const DEFAULT_SATURATION_CURVE: CurveLfoPoint[] = [
  { x: 0, y: -1, curve: -0.5 },
  { x: 0.5, y: 0, curve: 0.5 },
  { x: 1, y: 1, curve: 0 },
];

// "Copy Mode A" sample count.
export const COPY_MODE_POINT_COUNT = 17;

const CENTER_EPSILON = 0.004;

/**
 * Makes `points` odd-symmetric from the `side` half.
 * Tension mirrors negated: shape(t,-c) = 1-shape(1-t,c).
 * A centre point is forced to y 0.
 * Otherwise the centre segment's tension must be 0.
 */
export function mirrorCurve(points: CurveLfoPoint[], side: "left" | "right"): CurveLfoPoint[] {
  const sorted = [...points].sort((a, b) => a.x - b.x);
  // The result is symmetric, so no turning back.
  return mirrorFromLeft(side === "left" ? sorted : reflectCurve(sorted));
}

// Point k becomes `(1-x, -y)`. Tensions negate leftward.
function reflectCurve(sorted: CurveLfoPoint[]): CurveLfoPoint[] {
  const out: CurveLfoPoint[] = [];
  for (let k = sorted.length - 1; k >= 0; k--) {
    const p = sorted[k];
    out.push({ x: 1 - p.x, y: -p.y, curve: k > 0 ? -sorted[k - 1].curve : 0 });
  }
  return out;
}

function mirrorFromLeft(sorted: CurveLfoPoint[]): CurveLfoPoint[] {
  const left = sorted.filter((p) => p.x < 0.5 - CENTER_EPSILON).map((p) => ({ ...p }));
  const hasCentre = sorted.some((p) => Math.abs(p.x - 0.5) <= CENTER_EPSILON);
  if (left.length === 0) return sorted;

  left[0].x = 0;
  const last = left.length - 1;
  const out: CurveLfoPoint[] = [...left];

  if (hasCentre) {
    // Twin of the last segment into centre.
    out.push({ x: 0.5, y: 0, curve: -left[last].curve });
  } else {
    // Self-twin segment cannot bend.
    out[last] = { ...left[last], curve: 0 };
  }

  // Each twin segment takes `left[j - 1]` bend.
  for (let j = last; j >= 0; j--) {
    const p = left[j];
    out.push({ x: j === 0 ? 1 : 1 - p.x, y: -p.y, curve: j > 0 ? -left[j - 1].curve : 0 });
  }
  return out;
}
