/**
 * Shared shapes for small chip buttons and "+ Add" footers.
 * Callers pick a variant for color and meaning.
 */

// "active" is purple, reserved for control and modulation.
// "selected" is the accent, for unrelated mode choices.
// "action" is for verbs; "neutral" for unpicked choices.
export type ChipButtonVariant = "neutral" | "action" | "active" | "selected" | "danger" | "warn";

// Styles live in primitives.css. `nodrag` is a React Flow marker.

/** Chip shape plus color variant. */
export function chipButtonClass(variant: ChipButtonVariant = "neutral", extra = ""): string {
  return extra ? `nodrag chip-button chip-button--${variant} ${extra}` : `nodrag chip-button chip-button--${variant}`;
}

/** Full width list footer button, not an inline chip. */
export const ADD_ROW_BUTTON_CLASS = "nodrag add-row-button";
