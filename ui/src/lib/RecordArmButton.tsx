/**
 * The one record-arm control every recording surface shares: Mixer's
 * per-channel button (icon only), Recorder, MidiRecorder and Resampler
 * (dot + label). Before this existed each node drew its own arm button with
 * its own shape, dot treatment and animation, so the four ways to record
 * looked like four different features. Purely presentational: callers own
 * the param writes and pass the resolved state in.
 *
 * States, identical everywhere:
 *   idle      - neutral chip, grey dot
 *   armed     - tinted chip, solid dot
 *   waiting   - outlined chip, hollow dot (Ctrl+click armed, next bar line)
 *   recording - solid chip, no pulse (the user prefers static over a pulse)
 *
 * `accent` picks the color family. Red is recording; Resampler keeps its
 * own amber so a feedback-safe capture still reads as its own workflow.
 * Styles: ui/src/styles/primitives.css's "RecordArmButton.tsx" section.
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
  /** The label. Omit for the icon-only form (Mixer channel rows). */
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
    <button type="button" title={title} aria-label={ariaLabel} onClick={onClick} className={classes}>
      <span className="rec-arm__dot" aria-hidden="true" />
      {children}
    </button>
  );
}
