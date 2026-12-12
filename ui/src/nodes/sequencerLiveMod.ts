/**
 * Live Mod values for ticks on Sequencer step bars.
 * Only rows whose Mod param a route drives get one.
 * Smooth rows write a CSS var per frame, no render.
 * Pitch renders only when its whole semitone changes.
 */
import { useMemo, type RefObject } from "react";
import { useGraphStore } from "@/store";
import { edgesTargeting } from "@/store/selectors";
import { useLiveEffect, useLiveSelector } from "@/live/useLive";
import {
  CHANCE_MOD_PARAM_ID,
  DECAY_MOD_PARAM_ID,
  DECAY_PERCENT_MAX,
  PITCH_MOD_PARAM_ID,
  VELOCITY_MOD_PARAM_ID,
} from "@/nodes/sequencerShared";
import type { ValueRow } from "@/nodes/sequencerEdit";
import type { ParamDescriptor } from "@/types";

type VarRow = "velocity" | "decay" | "chance";

const MOD_PARAM_IDS: Record<VarRow | "pitch", number> = {
  velocity: VELOCITY_MOD_PARAM_ID,
  decay: DECAY_MOD_PARAM_ID,
  pitch: PITCH_MOD_PARAM_ID,
  chance: CHANCE_MOD_PARAM_ID,
};
const MOD_ROWS = Object.keys(MOD_PARAM_IDS) as (VarRow | "pitch")[];

// Bar fraction per unit of Mod, as SequencerProcessor applies it.
const FRACTION_PER_MOD: Record<VarRow, number> = { velocity: 1, decay: 100 / DECAY_PERCENT_MAX, chance: 1 };

export function liveModVar(row: ValueRow): string {
  return `--seq-live-${row}`;
}

export interface LiveMods {
  rows: ReadonlySet<ValueRow>;
  // Whole semitones of live Pitch Mod.
  pitch: number;
}

function useModVar(row: VarRow, nodeId: number, on: boolean, setValue: number, target: RefObject<HTMLElement | null>) {
  useLiveEffect("modulatedValues", on ? `${nodeId}:${MOD_PARAM_IDS[row]}` : undefined, (live) => {
    target.current?.style.setProperty(liveModVar(row), String((live ?? setValue) * FRACTION_PER_MOD[row]));
  });
}

/** `target` must hold every cell that draws a tick. */
export function useSequencerLiveMods(nodeId: number, params: ParamDescriptor[], target: RefObject<HTMLElement | null>): LiveMods {
  const param = (row: VarRow | "pitch") => params.find((p) => p.id === MOD_PARAM_IDS[row]);
  const rowsKey = useGraphStore((s) =>
    MOD_ROWS.filter((row) => edgesTargeting(s, nodeId, param(row)?.mappedControlPort).length > 0).join(",")
  );
  const rows = useMemo(() => new Set((rowsKey ? rowsKey.split(",") : []) as ValueRow[]), [rowsKey]);

  useModVar("velocity", nodeId, rows.has("velocity"), param("velocity")?.value ?? 0, target);
  useModVar("decay", nodeId, rows.has("decay"), param("decay")?.value ?? 0, target);
  useModVar("chance", nodeId, rows.has("chance"), param("chance")?.value ?? 0, target);

  const setPitch = param("pitch")?.value ?? 0;
  const pitch = useLiveSelector("modulatedValues", rows.has("pitch") ? `${nodeId}:${PITCH_MOD_PARAM_ID}` : undefined, (live) =>
    Math.round(live ?? setPitch)
  );
  return { rows, pitch };
}
