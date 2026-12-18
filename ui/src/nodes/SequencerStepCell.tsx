/**
 * One step in one row. Node lane and panel share it.
 * Layout owns size and grid lines through className.
 */
import { memo, type ReactNode } from "react";
import { CONDITION_SHORT } from "@/nodes/sequencerShared";
import { ROW_SPECS, fractionOf, type SequencerRow } from "@/nodes/sequencerEdit";
import { liveModVar } from "@/nodes/sequencerLiveMod";

export type TieState = "none" | "bridge" | "open";

export interface SequencerStepCellProps {
  row: SequencerRow;
  className: string;
  width: number;
  height: number;
  // Gate row: lit. Value rows: null value is a rest.
  on?: boolean;
  value?: number | null;
  // Drawn pitch behind the scale snapped one.
  ghost?: number | null;
  // Live modulated value tick. "var" adds the row's liveModVar.
  live?: "var" | number | null;
  viewMin?: number;
  viewMax?: number;
  tie?: TieState;
  // px of swing delay on the pill.
  gateShift?: number;
  // Set while the right edge tie seam is hovered.
  seamHint?: string;
  hint?: string;
}

function barStyle(v: number, zero: number, viewMin: number, viewMax: number) {
  const pos = fractionOf(v, { min: viewMin, max: viewMax });
  return { bottom: `${Math.min(zero, pos) * 100}%`, height: `${Math.max(Math.abs(pos - zero), 0.03) * 100}%` };
}

// Kept inside the cell, centred on the value.
function tickStyle(fraction: string) {
  return { bottom: `clamp(0px, calc(${fraction} * 100% - 1px), calc(100% - 2px))` };
}

function SequencerStepCellImpl({
  row,
  className,
  width,
  height,
  on = false,
  value = null,
  ghost = null,
  live = null,
  viewMin = 0,
  viewMax = 1,
  tie = "none",
  gateShift = 0,
  seamHint,
  hint,
}: SequencerStepCellProps) {
  let body: ReactNode;
  if (row === "gate") {
    body = (
      <>
        <div
          className={`sequencer-lane__gate${on ? " sequencer-lane__gate--on" : ""}`}
          style={gateShift ? { transform: `translateX(${gateShift}px)` } : undefined}
        />
        {tie !== "none" && on && <div className={`sequencer-lane__tie${tie === "open" ? " sequencer-lane__tie--open" : ""}`} />}
        {seamHint !== undefined && <div className="sequencer-lane__seam" data-hint={seamHint} />}
      </>
    );
  } else if (value === null) {
    body = <div className="sequencer-lane__rest" />;
  } else {
    const spec = ROW_SPECS[row];
    if (spec.display === "segments") {
      body = (
        <div className="sequencer-lane__segments">
          {Array.from({ length: value }, (_, i) => (
            <div key={i} className={`sequencer-lane__segment sequencer-lane__segment--${row}`} />
          ))}
        </div>
      );
    } else if (spec.display === "label") {
      const text = CONDITION_SHORT[value] ?? "";
      body = text ? <span className={`sequencer-lane__label sequencer-lane__label--${row}`}>{text}</span> : <div className="sequencer-lane__always" />;
    } else {
      const view = { min: viewMin, max: viewMax };
      const zero = spec.bipolar ? fractionOf(0, view) : 0;
      const tick =
        live === null
          ? null
          : live === "var"
            ? tickStyle(`(${fractionOf(value, view)} + var(${liveModVar(row)}, 0))`)
            : tickStyle(String(fractionOf(live, view)));
      body = (
        <>
          {ghost !== null && (
            <div className={`sequencer-lane__bar sequencer-lane__bar--${row} sequencer-lane__bar--ghost`} style={barStyle(ghost, zero, viewMin, viewMax)} />
          )}
          <div className={`sequencer-lane__bar sequencer-lane__bar--${row}`} style={barStyle(value, zero, viewMin, viewMax)} />
          {tick && <div className="sequencer-lane__live-tick" style={tick} />}
        </>
      );
    }
  }
  return (
    <div className={className} style={{ width, height }} data-hint={hint}>
      {body}
    </div>
  );
}

export const SequencerStepCell = memo(SequencerStepCellImpl);
