/**
 * Hint bar text. [Key] marks a keycap.
 * Precedence: data-hint, then title, then the tab default.
 */
import type { DockTab, EditorPanelKind } from "@/store";

export const EDITOR_HINTS: Record<EditorPanelKind, string> = {
  pianoroll:
    "[Click]: add a note   [Ctrl]+[Click] [Ctrl]+[Drag]: select   [Shift]+[Drag]: remove   [Alt]: off the grid   [Ctrl+C] [Ctrl+V] [Ctrl+D] [Del] [Q]   Arrows: nudge   [Ctrl]+[Wheel] [Alt]+[Wheel]: zoom",
  sequencer:
    "[Drag] the ruler: select   [Click] or [Drag] Gate: paint   [Drag] a value row: draw   [Click] Condition: cycle   [Left] [Right]: move selection, [Shift] resize, [Alt] shift steps   [Up] [Down]: target row   [Ctrl+C] [Ctrl+V] [Ctrl+D] [Del]   [Ctrl]+[Wheel]: zoom",
  audioLoop:
    "[Drag] a clip: move, [Alt] skips the snap   [Alt]+[Click]: split   [Shift]+[Click]: delete   [Ctrl]+[Drag]: select a zone   [S]: split at the playhead   [Ctrl]+[D]: duplicate",
  curveLfo:
    "[Double-click]: add a point, [Alt] off the grid   [Shift]+[Click] a point: delete   [Drag] the curve: bend   [Drag] empty space: box-select   [Alt]+[Drag]: paint steps   [Right-click]: more",
  oscillator:
    "[Click] empty space: add a point   [Shift]+[Click] a point: remove   [Drag] a point: move   [Drag] the curve: bend   One cycle of the shape is the waveform",
  saturation:
    "Left to right is the input, up is the output   [Click]: add a point   [Shift]+[Click]: remove   [Drag] the curve: bend   The ring is the loudest input",
};

export const TAB_HINTS: Record<Exclude<DockTab, "editor">, string> = {
  arrangement:
    "[Double-click] a lane: add a clip, the markers row: add a marker   [Alt]+[Click] a clip: split   [Shift]+[Click]: delete   [Ctrl]+[Drag]: select a zone   [Ctrl]+[Wheel]: zoom",
  overview:
    "[Drag] a node to place it   [Right-click] a node: Reveal in Graph or remove   Add nodes from the canvas with [Right-click] > Add to Overview",
  midi:
    "[Right-click] a knob > MIDI Learn, or + Learn here, then move a control   [Relearn] rebinds a row   Depth and takeover are per row",
};

/** Splits a hint into text and [Key] parts. */
export function hintParts(hint: string): { key: boolean; text: string }[] {
  return hint
    .split(/(\[[^\]]+\])/)
    .filter((s) => s.length > 0)
    .map((s) => (s.startsWith("[") && s.endsWith("]") ? { key: true, text: s.slice(1, -1) } : { key: false, text: s }));
}
