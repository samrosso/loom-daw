/**
 * Pure edit operations and view state for PianoRollEditor.tsx. Every
 * function takes the whole note list and returns a new one, so an edit is
 * one setPianoRollNotes call and one undo step. Notes are identified by
 * their `id` (lib/noteIds.ts), never by pitch and start.
 */
import type { MidiNoteDescriptor } from "@/types";
import { MIN_NOTE_LENGTH_BEATS, clamp } from "@/nodes/pianoRollShared";
import { nextNoteId } from "@/lib/noteIds";
import { SCALE_INTERVALS } from "@/nodes/scaleFitShared";
import { DEFAULT_LANES, parseLaneViews, type LaneView } from "@/nodes/pianoRollLanes";

export const LOWEST_MIDI = 0; // C-2
export const HIGHEST_MIDI = 127; // G8

// Every MIDI pitch, top row first.
export const FULL_PITCHES: number[] = (() => {
  const out: number[] = [];
  for (let p = HIGHEST_MIDI; p >= LOWEST_MIDI; p--) out.push(p);
  return out;
})();

/** Fold: only rows holding a note. An empty pattern keeps every row. */
export function foldPitches(notes: MidiNoteDescriptor[]): number[] {
  if (notes.length === 0) return FULL_PITCHES;
  const used = new Set(notes.map((n) => n.pitch));
  return FULL_PITCHES.filter((p) => used.has(p));
}

// ---- view state, saved in NodeDescriptor.editorView --------------------

export const GRID_OPTIONS: { label: string; stepsPerBeat: number }[] = [
  { label: "1/1", stepsPerBeat: 0.25 },
  { label: "1/2", stepsPerBeat: 0.5 },
  { label: "1/4", stepsPerBeat: 1 },
  { label: "1/8", stepsPerBeat: 2 },
  { label: "1/8T", stepsPerBeat: 3 },
  { label: "1/16", stepsPerBeat: 4 },
  { label: "1/16T", stepsPerBeat: 6 },
  { label: "1/32", stepsPerBeat: 8 },
];

export const MIN_PX_PER_BEAT = 6;
export const MAX_PX_PER_BEAT = 640;
export const MIN_ROW_PX = 6;
export const MAX_ROW_PX = 40;
export const DEFAULT_ROW_PX = 14;

export type FoldMode = "off" | "notes" | "key";

export const CHORD_SHAPES = ["off", "triad", "seventh", "ninth", "sus2", "sus4", "power", "octave"] as const;
export type ChordShape = (typeof CHORD_SHAPES)[number];
export const CHORD_LABELS: Record<ChordShape, string> = {
  off: "Single",
  triad: "Triad",
  seventh: "7th",
  ninth: "9th",
  sus2: "Sus2",
  sus4: "Sus4",
  power: "Power",
  octave: "Octave",
};

export interface PianoRollEditorView {
  stepsPerBeat: number;
  // Fold hides rows: those with no note, or those out of the scale.
  fold: FoldMode;
  // Plays notes through the node while editing them (D6 A).
  audition: boolean;
  // Step input: played notes land at the cursor and move it on.
  step: boolean;
  // The computer keyboard's lowest C while step input is on.
  stepOctave: number;
  // The node's scale (D3 A): root pitch class and an index into
  // scaleFitShared's SCALE_INTERVALS, -1 for none. It only guides editing:
  // rows out of key dim, pitch drags and transforms stay in key, the chord
  // brush builds on it. Playback never reads it.
  scaleRoot: number;
  scaleMode: number;
  // What one click places.
  chord: ChordShape;
  // Quantize: how far toward the grid (0..1) and how late the off-beat
  // steps land (0..1 of half a step).
  quantizeStrength: number;
  quantizeSwing: number;
  // The lane stack under the notes, top to bottom (pianoRollLanes.ts).
  lanes: LaneView[];
  // Another Piano Roll whose notes show as outlines, null for none.
  ghostNodeId: number | null;
  // Absent until the user zooms: the editor then fits the pattern.
  pxPerBeat?: number;
  rowPx: number;
  // Absent until the user scrolls: the editor then frames the notes.
  scrollX?: number;
  scrollY?: number;
}

export const DEFAULT_EDITOR_VIEW: PianoRollEditorView = {
  stepsPerBeat: 4,
  fold: "off",
  audition: true,
  step: false,
  stepOctave: 60,
  scaleRoot: 0,
  scaleMode: -1,
  chord: "off",
  quantizeStrength: 1,
  quantizeSwing: 0,
  lanes: DEFAULT_LANES,
  ghostNodeId: null,
  rowPx: DEFAULT_ROW_PX,
};

// Tolerant field by field, so a later field never breaks an older view.
export function parseEditorView(raw: string | undefined): PianoRollEditorView {
  if (!raw) return DEFAULT_EDITOR_VIEW;
  let o: Record<string, unknown>;
  try {
    const parsed: unknown = JSON.parse(raw);
    if (typeof parsed !== "object" || parsed === null) return DEFAULT_EDITOR_VIEW;
    o = parsed as Record<string, unknown>;
  } catch {
    return DEFAULT_EDITOR_VIEW;
  }
  const num = (k: string) => (typeof o[k] === "number" && Number.isFinite(o[k]) ? (o[k] as number) : undefined);
  const steps = num("stepsPerBeat");
  const mode = Math.round(num("scaleMode") ?? -1);
  // An older view saved a plain boolean `folded`.
  const fold: FoldMode =
    o.fold === "notes" || o.fold === "key" || o.fold === "off" ? o.fold : o.folded === true ? "notes" : "off";
  return {
    stepsPerBeat: GRID_OPTIONS.some((g) => g.stepsPerBeat === steps) ? (steps as number) : DEFAULT_EDITOR_VIEW.stepsPerBeat,
    fold,
    audition: typeof o.audition === "boolean" ? o.audition : true,
    step: typeof o.step === "boolean" ? o.step : false,
    stepOctave: clamp(Math.round((num("stepOctave") ?? 60) / 12) * 12, 0, 108),
    scaleRoot: clamp(Math.round(num("scaleRoot") ?? 0), 0, 11),
    scaleMode: SCALE_INTERVALS[mode] ? mode : -1,
    chord: CHORD_SHAPES.includes(o.chord as ChordShape) ? (o.chord as ChordShape) : "off",
    quantizeStrength: clamp(num("quantizeStrength") ?? 1, 0, 1),
    quantizeSwing: clamp(num("quantizeSwing") ?? 0, 0, 1),
    lanes: parseLaneViews(o.lanes),
    ghostNodeId: num("ghostNodeId") ?? null,
    pxPerBeat: num("pxPerBeat") === undefined ? undefined : clamp(num("pxPerBeat") as number, MIN_PX_PER_BEAT, MAX_PX_PER_BEAT),
    rowPx: clamp(num("rowPx") ?? DEFAULT_ROW_PX, MIN_ROW_PX, MAX_ROW_PX),
    scrollX: num("scrollX"),
    scrollY: num("scrollY"),
  };
}

// ---- scale ---------------------------------------------------------------

/** The 12-bit pitch-class set of the view's scale, or null with no scale. */
export function scaleMask(view: Pick<PianoRollEditorView, "scaleRoot" | "scaleMode">): number | null {
  const intervals = view.scaleMode >= 0 ? SCALE_INTERVALS[view.scaleMode] : null;
  if (!intervals) return null;
  let mask = 0;
  for (const i of intervals) mask |= 1 << ((view.scaleRoot + i) % 12);
  return mask;
}

export function inScale(mask: number | null, pitch: number): boolean {
  return mask === null || (mask & (1 << (((pitch % 12) + 12) % 12))) !== 0;
}

/** The nearest in-key pitch, ties going `prefer` (+1 up, -1 down). */
export function snapToScale(mask: number | null, pitch: number, prefer = 1): number {
  if (inScale(mask, pitch)) return pitch;
  for (let d = 1; d < 12; d++) {
    const a = pitch + d * prefer;
    const b = pitch - d * prefer;
    if (a >= LOWEST_MIDI && a <= HIGHEST_MIDI && inScale(mask, a)) return a;
    if (b >= LOWEST_MIDI && b <= HIGHEST_MIDI && inScale(mask, b)) return b;
  }
  return pitch;
}

/** `pitch` moved by `degrees` steps of the scale (semitones with no scale). */
export function moveByDegrees(mask: number | null, pitch: number, degrees: number): number {
  if (mask === null) return clamp(pitch + degrees, LOWEST_MIDI, HIGHEST_MIDI);
  let p = snapToScale(mask, pitch, degrees >= 0 ? 1 : -1);
  const dir = Math.sign(degrees);
  for (let left = Math.abs(degrees); left > 0; ) {
    const next = p + dir;
    if (next < LOWEST_MIDI || next > HIGHEST_MIDI) break;
    p = next;
    if (inScale(mask, p)) left--;
  }
  return p;
}

/** The pitches one click places for a chord shape on `root`. */
export function chordPitches(shape: ChordShape, mask: number | null, root: number): number[] {
  if (shape === "off") return [root];
  if (shape === "octave") return [root, root + 12].filter((p) => p <= HIGHEST_MIDI);
  if (mask === null) {
    const semis: Record<Exclude<ChordShape, "off" | "octave">, number[]> = {
      triad: [0, 4, 7],
      seventh: [0, 4, 7, 11],
      ninth: [0, 4, 7, 11, 14],
      sus2: [0, 2, 7],
      sus4: [0, 5, 7],
      power: [0, 7],
    };
    return semis[shape].map((s) => root + s).filter((p) => p <= HIGHEST_MIDI);
  }
  // Built on the scale: stacked thirds are every other degree.
  const degrees: Record<Exclude<ChordShape, "off" | "octave">, number[]> = {
    triad: [0, 2, 4],
    seventh: [0, 2, 4, 6],
    ninth: [0, 2, 4, 6, 8],
    sus2: [0, 1, 4],
    sus4: [0, 3, 4],
    power: [0, 4],
  };
  const base = snapToScale(mask, root);
  return [...new Set(degrees[shape].map((d) => moveByDegrees(mask, base, d)))];
}
// ---- edits --------------------------------------------------------------

export function snapTo(beats: number, step: number): number {
  return Math.round(beats / step) * step;
}

export function noteEnd(n: MidiNoteDescriptor): number {
  return n.startBeat + n.lengthBeats;
}

/**
 * Drops every note outside `changed` that shares a pitch and overlaps one
 * inside it: two same-pitch notes sounding at once is not a state the
 * editor creates. Changed notes never remove each other.
 */
export function dropOverlaps(notes: MidiNoteDescriptor[], changed: Set<number>): MidiNoteDescriptor[] {
  const byPitch = new Map<number, MidiNoteDescriptor[]>();
  for (const n of notes) {
    if (!changed.has(n.id ?? 0)) continue;
    const list = byPitch.get(n.pitch);
    if (list) list.push(n);
    else byPitch.set(n.pitch, [n]);
  }
  return notes.filter((n) => {
    if (changed.has(n.id ?? 0)) return true;
    const rivals = byPitch.get(n.pitch);
    if (!rivals) return true;
    return !rivals.some((c) => n.startBeat < noteEnd(c) - 1e-9 && c.startBeat < noteEnd(n) - 1e-9);
  });
}

export type DragMode = "move" | "resize-start" | "resize-end";

export interface DragDelta {
  beats: number; // already snapped by the caller
  rows: number; // visible rows, down is positive
}

/**
 * The selection after a drag, clamped as a block so the notes keep their
 * shape against the pattern's edges and the pitch range. Moves go through
 * `pitches`, the visible rows, so a folded grid only offers shown pitches.
 */
export function dragNotes(
  notes: MidiNoteDescriptor[],
  ids: Set<number>,
  mode: DragMode,
  delta: DragDelta,
  pitches: number[],
  rowOf: Map<number, number>,
  timelineBeats: number
): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  let dBeats = delta.beats;
  let dRows = delta.rows;

  if (mode === "move") {
    const minStart = Math.min(...sel.map((n) => n.startBeat));
    const maxEnd = Math.max(...sel.map(noteEnd));
    dBeats = clamp(dBeats, -minStart, Math.max(0, timelineBeats - maxEnd));
    // A note folded out of view (Fold "key" hides out-of-key pitches, but
    // Ctrl+A still selects it) has no row. It used to read as row 0 and
    // land on the top visible pitch; it now keeps its pitch, moves in time
    // only, and plays no part in the row clamp.
    const rows = sel.map((n) => rowOf.get(n.pitch)).filter((r): r is number => r !== undefined);
    if (rows.length > 0) dRows = clamp(dRows, -Math.min(...rows), pitches.length - 1 - Math.max(...rows));
  }

  return notes.map((n) => {
    if (!ids.has(n.id ?? 0)) return n;
    if (mode === "move") {
      const visibleRow = rowOf.get(n.pitch);
      const pitch = visibleRow === undefined ? n.pitch : (pitches[visibleRow + dRows] ?? n.pitch);
      return { ...n, startBeat: Math.max(0, n.startBeat + dBeats), pitch };
    }
    if (mode === "resize-end") {
      const max = Math.max(MIN_NOTE_LENGTH_BEATS, timelineBeats - n.startBeat);
      return { ...n, lengthBeats: clamp(n.lengthBeats + dBeats, MIN_NOTE_LENGTH_BEATS, max) };
    }
    const end = noteEnd(n);
    const start = clamp(n.startBeat + dBeats, 0, end - MIN_NOTE_LENGTH_BEATS);
    return { ...n, startBeat: start, lengthBeats: end - start };
  });
}

/** Transposes the selection by semitones, as a block within 0..127. */
export function transposeNotes(notes: MidiNoteDescriptor[], ids: Set<number>, semitones: number): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  const lo = Math.min(...sel.map((n) => n.pitch));
  const hi = Math.max(...sel.map((n) => n.pitch));
  const d = clamp(semitones, LOWEST_MIDI - lo, HIGHEST_MIDI - hi);
  if (d === 0) return notes;
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, pitch: n.pitch + d } : n));
}

/** Shifts the selection in time, as a block within the timeline. */
export function shiftNotes(notes: MidiNoteDescriptor[], ids: Set<number>, beats: number, timelineBeats: number): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  const minStart = Math.min(...sel.map((n) => n.startBeat));
  const maxEnd = Math.max(...sel.map(noteEnd));
  const d = clamp(beats, -minStart, Math.max(0, timelineBeats - maxEnd));
  if (Math.abs(d) < 1e-9) return notes;
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, startBeat: n.startBeat + d } : n));
}

/**
 * Moves each selected note's start toward the grid, keeping its length.
 * `strength` 1 lands on the grid, 0.5 halfway. `swing` delays every second
 * grid step by up to half a step.
 */
export function quantizeNotes(
  notes: MidiNoteDescriptor[],
  ids: Set<number>,
  step: number,
  strength = 1,
  swing = 0
): MidiNoteDescriptor[] {
  return notes.map((n) => {
    if (!ids.has(n.id ?? 0)) return n;
    const index = Math.round(n.startBeat / step);
    const target = index * step + (index % 2 === 1 ? swing * step * 0.5 : 0);
    return { ...n, startBeat: Math.max(0, n.startBeat + (target - n.startBeat) * strength) };
  });
}

/** Small random nudges: start by up to a tenth of a step, velocity by up to 10. */
export function humanizeNotes(notes: MidiNoteDescriptor[], ids: Set<number>, step: number, timelineBeats: number): MidiNoteDescriptor[] {
  return notes.map((n) => {
    if (!ids.has(n.id ?? 0)) return n;
    const start = clamp(n.startBeat + (Math.random() * 2 - 1) * step * 0.1, 0, Math.max(0, timelineBeats - n.lengthBeats));
    const velocity = clamp(n.velocity + ((Math.random() * 2 - 1) * 10) / 127, 1 / 127, 1);
    return { ...n, startBeat: start, velocity };
  });
}

/** Transposes the selection by scale degrees (semitones with no scale). */
export function transposeByDegrees(
  notes: MidiNoteDescriptor[],
  ids: Set<number>,
  degrees: number,
  mask: number | null
): MidiNoteDescriptor[] {
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, pitch: moveByDegrees(mask, n.pitch, degrees) } : n));
}

/** Each selected note lasts until the next later start in the selection. */
export function legatoNotes(notes: MidiNoteDescriptor[], ids: Set<number>): MidiNoteDescriptor[] {
  const starts = [...new Set(notes.filter((n) => ids.has(n.id ?? 0)).map((n) => n.startBeat))].sort((a, b) => a - b);
  return notes.map((n) => {
    if (!ids.has(n.id ?? 0)) return n;
    const next = starts.find((s) => s > n.startBeat + 1e-9);
    return next === undefined ? n : { ...n, lengthBeats: Math.max(MIN_NOTE_LENGTH_BEATS, next - n.startBeat) };
  });
}

/** Plays the selection backwards in time within its own span. */
export function reverseNotes(notes: MidiNoteDescriptor[], ids: Set<number>): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  const lo = Math.min(...sel.map((n) => n.startBeat));
  const hi = Math.max(...sel.map(noteEnd));
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, startBeat: lo + hi - noteEnd(n) } : n));
}

/** Mirrors the selection's pitches upside down, kept in key. */
export function invertNotes(notes: MidiNoteDescriptor[], ids: Set<number>, mask: number | null): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  const lo = Math.min(...sel.map((n) => n.pitch));
  const hi = Math.max(...sel.map((n) => n.pitch));
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, pitch: snapToScale(mask, lo + hi - n.pitch) } : n));
}

/** Velocities ramp linearly by start time, from `from` to `to` (0..1). */
export function rampVelocity(notes: MidiNoteDescriptor[], ids: Set<number>, from: number, to: number): MidiNoteDescriptor[] {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return notes;
  const lo = Math.min(...sel.map((n) => n.startBeat));
  const hi = Math.max(...sel.map((n) => n.startBeat));
  return notes.map((n) => {
    if (!ids.has(n.id ?? 0)) return n;
    const t = hi > lo ? (n.startBeat - lo) / (hi - lo) : 1;
    return { ...n, velocity: clamp(from + (to - from) * t, 1 / 127, 1) };
  });
}

/** Applies one field to every selected note. */
export function setOnSelection(
  notes: MidiNoteDescriptor[],
  ids: Set<number>,
  patch: (n: MidiNoteDescriptor) => Partial<MidiNoteDescriptor>
): MidiNoteDescriptor[] {
  return notes.map((n) => (ids.has(n.id ?? 0) ? { ...n, ...patch(n) } : n));
}

// ---- clipboard ------------------------------------------------------------

// Notes relative to the copied block's first start. Module level, so a copy
// pastes into any Piano Roll.
export interface NoteClip {
  notes: MidiNoteDescriptor[];
  spanBeats: number;
}

let clipboard: NoteClip | null = null;

export function readClipboard(): NoteClip | null {
  return clipboard;
}

export function copyNotes(notes: MidiNoteDescriptor[], ids: Set<number>): NoteClip | null {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return null;
  const minStart = Math.min(...sel.map((n) => n.startBeat));
  const maxEnd = Math.max(...sel.map(noteEnd));
  clipboard = { notes: sel.map((n) => ({ ...n, startBeat: n.startBeat - minStart })), spanBeats: maxEnd - minStart };
  return clipboard;
}

/**
 * Places a clip at `atBeat`. Fresh ids; whatever the pasted notes land on
 * is dropped. Notes past the timeline's end are cut.
 */
export function pasteNotes(
  notes: MidiNoteDescriptor[],
  clip: NoteClip,
  atBeat: number,
  timelineBeats: number
): { notes: MidiNoteDescriptor[]; ids: Set<number> } {
  let id = nextNoteId(notes);
  const ids = new Set<number>();
  const added: MidiNoteDescriptor[] = [];
  for (const n of clip.notes) {
    const startBeat = atBeat + n.startBeat;
    if (startBeat >= timelineBeats - 1e-9) continue;
    const lengthBeats = Math.max(MIN_NOTE_LENGTH_BEATS, Math.min(n.lengthBeats, timelineBeats - startBeat));
    ids.add(id);
    added.push({ ...n, startBeat, lengthBeats, id: id++ });
  }
  return { notes: dropOverlaps([...notes, ...added], ids), ids };
}

/** Copies the selection right after itself, its span rounded up to the grid. */
export function duplicateNotes(
  notes: MidiNoteDescriptor[],
  ids: Set<number>,
  step: number,
  timelineBeats: number
): { notes: MidiNoteDescriptor[]; ids: Set<number> } | null {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return null;
  const minStart = Math.min(...sel.map((n) => n.startBeat));
  const maxEnd = Math.max(...sel.map(noteEnd));
  const span = Math.max(step, Math.ceil((maxEnd - minStart) / step - 1e-9) * step);
  const clip: NoteClip = { notes: sel.map((n) => ({ ...n, startBeat: n.startBeat - minStart })), spanBeats: span };
  return pasteNotes(notes, clip, minStart + span, timelineBeats);
}

// ---- selection summary for the sub-bar -------------------------------------

export interface SelectionSummary {
  count: number;
  start: number;
  length: number | null; // null when mixed
  lowPitch: number;
  highPitch: number;
  lowVelocity: number;
  highVelocity: number;
  lowChance: number;
  highChance: number;
}

export function summarize(notes: MidiNoteDescriptor[], ids: Set<number>): SelectionSummary | null {
  const sel = notes.filter((n) => ids.has(n.id ?? 0));
  if (sel.length === 0) return null;
  const length = sel.every((n) => Math.abs(n.lengthBeats - sel[0].lengthBeats) < 1e-9) ? sel[0].lengthBeats : null;
  const chance = sel.map((n) => n.chance ?? 1);
  return {
    count: sel.length,
    start: Math.min(...sel.map((n) => n.startBeat)),
    length,
    lowPitch: Math.min(...sel.map((n) => n.pitch)),
    highPitch: Math.max(...sel.map((n) => n.pitch)),
    lowVelocity: Math.min(...sel.map((n) => n.velocity)),
    highVelocity: Math.max(...sel.map((n) => n.velocity)),
    lowChance: Math.min(...chance),
    highChance: Math.max(...chance),
  };
}
