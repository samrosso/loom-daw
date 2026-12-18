/**
 * The one record-arm control for every recording surface.
 * Presentational: callers own param writes and state.
 *
 *   idle: neutral chip, grey dot.
 *   armed: tinted chip, solid dot.
 *   waiting: outlined chip, hollow dot, until next bar.
 *   recording: solid chip, never pulses.
 *
 * Recording is red. Resampler keeps amber.
 */
import type { MouseEvent, ReactNode } from "react";

export type RecordArmState = "idle" | "armed" | "waiting" | "recording";
export type RecordArmAccent = "red" | "amber";

export function recordArmState(armed: boolean, recording: boolean, waitingForBar = false): RecordArmState {
  if (recording) return "recording";
  if (!armed) return "idle";
  return waitingForBar ? "waiting" : "armed";
}

export function RecordArmButton({
  state,
  accent = "red",
  title,
  ariaLabel,
  onClick,
  children,
}: {
  state: RecordArmState;
  accent?: RecordArmAccent;
  title: string;
  ariaLabel?: string;
  onClick: (e: MouseEvent<HTMLButtonElement>) => void;
  /** Omit for icon only. */
  children?: ReactNode;
}) {
  const classes = [
    "nodrag chip-button rec-arm",
    state === "idle" ? "chip-button--neutral" : `rec-arm--${state}`,
    accent === "amber" ? "rec-arm--amber" : "",
    children ? "rec-arm--labeled" : "",
  ]
    .filter(Boolean)
    .join(" ");

  return (
    <button type="button" title={title} aria-label={ariaLabel}
      aria-pressed={state !== "idle"}
      onClick={onClick} className={classes}>
      <span className="rec-arm__dot" aria-hidden="true" />
      {children}
    </button>
  );
}
