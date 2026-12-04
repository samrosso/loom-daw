/**
 * Shared visual language for the small inline "chip" buttons scattered
 * across the node components — ParamKnob's mod/grp toggles, its per-edge
 * uni/bi toggle, MixerNode's Mute/remove buttons, MacroNode's/
 * MidiSwitchNode's per-row remove buttons, and so on. Before this file
 * existed each one had quietly drifted its own slightly different padding/
 * border-width/leading/text-size (e.g. MixerNode's old Mute button was a
 * fixed h-4 w-4 square with no horizontal padding, while its own neighboring
 * remove button used px-1 py-0.5 — two different shapes doing the same job
 * a centimeter apart). Centralizing the shape here — every caller still
 * picks its own `variant` for color/meaning — is what keeps them all
 * matching by construction instead of by every call site remembering to
 * copy the right Tailwind string.
 *
 * `ADD_ROW_BUTTON_CLASS` is the second, distinct button family also
 * unified here: the full-width "+ Add ..." list-footer actions
 * (MixerNode/MidiSwitchNode/MacroNode's own "Add Input"/"Add Knob"), styled
 * after GroupIONode.tsx's own dashed-border "+ Add Port" button — that one
 * predates this file and set the precedent the other three now follow
 * instead of each inventing a slightly different treatment.
 */

// "active" is purple and reserved for control and modulation (the "mod" toggle and
// friends). "selected" is the accent, the Knob's own arc color: the chosen option of a plain mode/choice
// switch that has nothing to do with modulation (e.g. Sampler's
// Classic/One-Shot, Trigger/Gate, Loop).
export type ChipButtonVariant = "neutral" | "active" | "selected" | "danger" | "warn";

// Shape/color rules live in ui/src/styles/primitives.css's "buttonStyles.ts"
// section (.chip-button + .chip-button--<variant>). `nodrag` (a React Flow/
// xyflow behavior marker, not a style) stays a literal class alongside the
// semantic ones — see AGENTS.md's Global Constraints on this migration.

/** Composes the shared chip-button shape with a color variant. */
export function chipButtonClass(variant: ChipButtonVariant = "neutral", extra = ""): string {
  return extra ? `nodrag chip-button chip-button--${variant} ${extra}` : `nodrag chip-button chip-button--${variant}`;
}

/**
 * The full-width "+ Add ..." list-footer action — see this file's own
 * top comment for why this is a second, deliberately different family from
 * the chip buttons above (a list footer, not an inline per-row control).
 * Styled by .add-row-button in ui/src/styles/primitives.css.
 */
export const ADD_ROW_BUTTON_CLASS = "nodrag add-row-button";
