/**
 * The Custom Curve node's param ids and the param-derived values both its
 * node (CurveLfoNode.tsx) and its editor (CurveLfoEditor.tsx) read. Ids are
 * Source/Nodes/CurveLfoProcessor.h's own constexpr ids, hand-synced (no
 * shared schema, AGENTS.md gotcha 8).
 */
import type { ParamDescriptor } from "@/types";
import type { CurveOutputStage } from "@/nodes/curveLfoShared";

export const RATE_HZ_PARAM_ID = 1;
export const SYNC_ENABLED_PARAM_ID = 2;
export const SYNC_DIVISION_PARAM_ID = 3;
export const PHASE_OFFSET_PARAM_ID = 4;
export const ONE_SHOT_PARAM_ID = 5;
export const DELAY_MS_PARAM_ID = 6;
export const RISE_MS_PARAM_ID = 7;
export const DELAY_BEATS_PARAM_ID = 8;
export const RISE_BEATS_PARAM_ID = 9;
export const AMOUNT_PARAM_ID = 10;
export const OFFSET_PARAM_ID = 11;
export const SLEW_MS_PARAM_ID = 12;
export const UNIPOLAR_PARAM_ID = 13;

function valueOf(params: ParamDescriptor[], id: number, fallback: number): number {
  return params.find((p) => p.id === id)?.value ?? fallback;
}

export function outputStageOf(params: ParamDescriptor[]): CurveOutputStage {
  return {
    unipolar: valueOf(params, UNIPOLAR_PARAM_ID, 0) >= 0.5,
    amount: valueOf(params, AMOUNT_PARAM_ID, 1),
    offset: valueOf(params, OFFSET_PARAM_ID, 0),
  };
}

// Delay and Rise measured in cycles of the curve, the unit the editor's x
// axis is drawn in. Synced: beats over the cycle's length in beats. Free:
// seconds times Rate. Mirrors CurveLfoProcessor::processBlock's own
// ms-or-beats choice.
export interface CurveEnvelopeCycles {
  delay: number;
  rise: number;
}

export function envelopeCyclesOf(params: ParamDescriptor[]): CurveEnvelopeCycles {
  const synced = valueOf(params, SYNC_ENABLED_PARAM_ID, 0) >= 0.5;
  if (synced) {
    const lengthBeats = Math.max(0.0625, valueOf(params, SYNC_DIVISION_PARAM_ID, 1));
    return {
      delay: valueOf(params, DELAY_BEATS_PARAM_ID, 0) / lengthBeats,
      rise: valueOf(params, RISE_BEATS_PARAM_ID, 0) / lengthBeats,
    };
  }
  const hz = Math.max(0.001, valueOf(params, RATE_HZ_PARAM_ID, 1));
  return {
    delay: valueOf(params, DELAY_MS_PARAM_ID, 0) * 0.001 * hz,
    rise: valueOf(params, RISE_MS_PARAM_ID, 0) * 0.001 * hz,
  };
}
