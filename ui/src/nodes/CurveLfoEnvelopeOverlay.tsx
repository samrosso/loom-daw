/**
 * Delay and Rise drawn on the curve editor canvas.
 * Matches the "output stage" notes in CurveLfoProcessor.h.
 * Loop runs phase under Delay; One Shot waits it out.
 * The fade follows Unipolar, so it starts at the floor.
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

// Gain `t` cycles after trigger: Delay, then linear Rise.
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

// Caption: both lengths in cycles, plus overflow note.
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
      // Cycles after trigger when this phase is read.
      const t = oneShot ? phase - phaseOffset : wrap01(phase - phaseOffset);
      if (t < 0) {
        pen = false; // One Shot skips the curve before Phase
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

  // Loop only: the Delay stretch, wrapping the right edge.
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
