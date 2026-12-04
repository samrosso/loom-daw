/**
 * Shared constants and pure helpers for the Saturation node
 * (SaturationNode.tsx) and its Custom curve editor (SaturationCurveEditor.tsx).
 *
 * Param ids, enum orders and the default curve mirror
 * Source/Nodes/SaturationProcessor.h by hand (AGENTS.md gotcha 8). No shaper
 * math lives here on purpose: the transfer display and "Copy Mode A" both
 * read curves the backend computed, so the two sides can never disagree.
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

// SaturationProcessor::defaultCustomCurve(): a gentle saturation S.
export const DEFAULT_SATURATION_CURVE: CurveLfoPoint[] = [
  { x: 0, y: -1, curve: -0.5 },
  { x: 0.5, y: 0, curve: 0.5 },
  { x: 1, y: 1, curve: 0 },
];

// Points the editor's "Copy Mode A" samples Mode A into.
export const COPY_MODE_POINT_COUNT = 17;

const CENTER_EPSILON = 0.004;

/**
 * Rebuilds `points` odd-symmetric around the curve's centre (input 0), from
 * the half that `side` names: a point at x keeps a twin at 1 - x with y
 * negated. Tension mirrors too. A segment from (x0, y0) to (x1, y1) bent by
 * c reflects to the segment from (1 - x1, -y1) to (1 - x0, -y0) bent by -c,
 * since automationTensionShape's family is symmetric (shape(t, -c) =
 * 1 - shape(1 - t, c)). A centre point is forced to y 0. Without one, the
 * segment crossing the centre is its own twin, so its tension must be 0.
 */
export function mirrorCurve(points: CurveLfoPoint[], side: "left" | "right"): CurveLfoPoint[] {
  const sorted = [...points].sort((a, b) => a.x - b.x);
  // A right-side edit is turned into a left-side one first. The result is
  // odd-symmetric, so it is its own reflection and needs no turning back.
  return mirrorFromLeft(side === "left" ? sorted : reflectCurve(sorted));
}

// The whole curve turned around the centre: point k becomes (1 - x, -y),
// order reverses, and each segment's tension moves to its new left end,
// negated.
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
    // Centre -> twin(last) is the twin of last -> centre.
    out.push({ x: 0.5, y: 0, curve: -left[last].curve });
  } else {
    // last -> twin(last) is its own twin, so it cannot bend.
    out[last] = { ...left[last], curve: 0 };
  }

  // twin(left[j]) starts the twin of the segment ending at left[j], which
  // left[j - 1] bends. twin(left[0]) is the final point at x = 1.
  for (let j = last; j >= 0; j--) {
    const p = left[j];
    out.push({ x: j === 0 ? 1 : 1 - p.x, y: -p.y, curve: j > 0 ? -left[j - 1].curve : 0 });
  }
  return out;
}
