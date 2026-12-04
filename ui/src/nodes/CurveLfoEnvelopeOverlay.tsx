/**
 * Delay and Rise drawn on the Custom Curve editor's canvas: the node's
 * fade-in after a trigger, in the same cycle units as the x axis
 * (curveLfoParams.ts envelopeCyclesOf). A shaded band covers the Delay
 * and a dashed line shows the curve's first pass under the fade, as if
 * triggered by a Note On, so Phase decides where in the curve it starts.
 * A transport-locked start can land anywhere in the cycle instead.
 *
 * Matches CurveLfoProcessor.h's "Delay/Rise" and "output stage" DESIGN
 * NOTEs: in Loop the phase runs under the Delay, so the band sits on the
 * canvas; in One Shot the pass waits the Delay out, so only the Rise
 * shows on the curve. The fade multiplies after Unipolar, so a unipolar
 * curve fades from its floor (-1 as drawn), not its midline.
 */
import { useMemo } from "react";
import { evaluateCurve, evaluateOneShotCurve } from "@/nodes/curveLfoShared";
import { HEIGHT, WIDTH, yToPixel } from "@/nodes/curveLfoEditorMath";
import type { CurveEnvelopeCycles } from "@/nodes/curveLfoParams";
import type { CurveLfoPoint } from "@/types";

const STEP_PX = 2;

function wrap01(v: number): number {
  return v - Math.floor(v);
}

// The gain at `t` cycles after the trigger, 0 through the Delay, then a
// linear ramp over the Rise.
function gainAt(t: number, env: CurveEnvelopeCycles): number {
  if (t < env.delay) return 0;
  return env.rise > 0 ? Math.min(1, (t - env.delay) / env.rise) : 1;
}

export function hasEnvelope(env: CurveEnvelopeCycles): boolean {
  return env.delay > 1e-6 || env.rise > 1e-6;
}

function cycles(v: number): string {
  return v < 10 ? v.toFixed(2) : v.toFixed(0);
}

// The caption shown over the canvas: both lengths in cycles, and a note
// when the fade runs past the cycle drawn here.
export function envelopeCaption(env: CurveEnvelopeCycles, oneShot: boolean): string {
  const parts: string[] = [];
  if (env.delay > 1e-6) parts.push(`Delay ${cycles(env.delay)} cyc`);
  if (env.rise > 1e-6) parts.push(`Rise ${cycles(env.rise)} cyc`);
  const end = oneShot ? env.rise : env.delay + env.rise;
  if (end > 1) parts.push(`fade ends in cycle ${Math.ceil(end)}`);
  return parts.join(" · ");
}

export function CurveLfoEnvelopeOverlay({
  points,
  env,
  oneShot,
  unipolar,
  phaseOffset,
}: {
  points: CurveLfoPoint[];
  env: CurveEnvelopeCycles;
  oneShot: boolean;
  unipolar: boolean;
  phaseOffset: number;
}) {
  const path = useMemo(() => {
    const parts: string[] = [];
    let pen = false;
    for (let px = 0; px <= WIDTH; px += STEP_PX) {
      const phase = px / WIDTH;
      // Cycles since the trigger at which the curve reads this phase.
      const t = oneShot ? phase - phaseOffset : wrap01(phase - phaseOffset);
      if (t < 0) {
        pen = false; // One Shot never plays the curve before its Phase
        continue;
      }
      const raw = oneShot ? evaluateOneShotCurve(points, Math.min(1, phase)) : evaluateCurve(points, wrap01(phase));
      const gain = oneShot ? gainAt(t + env.delay, env) : gainAt(t, env);
      const faded = unipolar ? (raw + 1) * gain - 1 : raw * gain;
      parts.push(`${pen ? "L" : "M"}${px},${yToPixel(faded).toFixed(1)}`);
      pen = true;
    }
    return parts.join(" ");
  }, [points, env, oneShot, unipolar, phaseOffset]);

  // Loop only: the stretch of this cycle spent inside the Delay, starting
  // at the Phase the trigger lands on. It wraps past the right edge.
  const delayBands = useMemo(() => {
    if (oneShot || env.delay <= 1e-6) return [];
    const width = Math.min(1, env.delay);
    const start = wrap01(phaseOffset);
    const end = start + width;
    return end <= 1
      ? [{ x: start, w: width }]
      : [
          { x: start, w: 1 - start },
          { x: 0, w: end - 1 },
        ];
  }, [oneShot, env.delay, phaseOffset]);

  return (
    <g className="curve-lfo-editor__envelope" style={{ pointerEvents: "none" }}>
      {delayBands.map((b) => (
        <rect
          key={b.x}
          x={b.x * WIDTH}
          y={0}
          width={b.w * WIDTH}
          height={HEIGHT}
          className="curve-lfo-editor__delay-band"
        />
      ))}
      <path d={path} className="curve-lfo-editor__envelope-line" />
    </g>
  );
}
