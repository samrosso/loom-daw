import { useRef } from "react";
import { useGraphStore } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { chipButtonClass } from "@/lib/buttonStyles";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import type { ParamDescriptor } from "@/types";

// maxLengthBeats of both LooperProcessor and ResamplerProcessor.
export const MAX_LENGTH_BEATS = 64;
// Default when leaving the open length: one bar.
export const DEFAULT_FIXED_BEATS = 4;

// A length param where 0 means open-ended.
// Open, the field shows openBeats or the last fixed length.
export function LengthChoice({
  nodeId,
  param,
  openLabel,
  openTitle,
  fixedTitle,
  rowClassName,
  openFieldClassName,
  openBeats = 0,
}: {
  nodeId: number;
  param: ParamDescriptor;
  openLabel: string;
  openTitle: string;
  fixedTitle: string;
  rowClassName: string;
  openFieldClassName: string;
  openBeats?: number;
}) {
  const open = param.value <= 0;
  const lastFixed = useRef(open ? DEFAULT_FIXED_BEATS : param.value);
  if (!open) lastFixed.current = param.value;
  const shownOpenBeats = openBeats > 0 ? openBeats : lastFixed.current;

  const live = (beats: number) => useGraphStore.getState().setParamValueLive(nodeId, param.id, beats);
  const commit = (beats: number) => void commitParam(nodeId, param.id, beats);

  return (
    <div className={`${rowClassName} param-chips`}>
      <button
        type="button"
        title={open ? openTitle : fixedTitle}
        aria-pressed={open}
        onClick={() => commit(open ? shownOpenBeats : 0)}
        className={chipButtonClass(open ? "selected" : "neutral")}
      >
        {openLabel}
      </button>
      <LengthField
        className={open ? openFieldClassName : undefined}
        beats={open ? shownOpenBeats : param.value}
        onChange={live}
        onCommit={commit}
        min={SIXTEENTH_BEATS}
        max={MAX_LENGTH_BEATS}
      />
    </div>
  );
}
