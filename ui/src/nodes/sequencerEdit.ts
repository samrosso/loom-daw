/**
 * Pure step edits for SequencerLane and SequencerEditor.
 * Each returns notes for one setSequencerSteps undo step.
 * Values are in display units, converted via ROW_SPECS.
 * Value rows only touch active steps.
 * On Gate, Shift and Reverse move whole steps.
 */
import type { MidiNoteDescriptor } from "@/types";
import {
  FIXED_PITCH,
  DEFAULT_VELOCITY,
  DEFAULT_DECAY_FRACTION,
  MIDI_VELOCITY_MAX,
  DECAY_PERCENT_MAX,
  CHANCE_PERCENT_MAX,
  MIN_STEP_PITCH,
  MAX_STEP_PITCH,
  chanceOf,
  chanceToPercent,
  percentToChance,
  decayFractionOf,
  decayFractionToPercent,
  percentToDecayFraction,
  midiToVelocity,
  stepPitchOffsetOf,
  velocityToMidi,
  formatPitchOffset,
  MAX_RATCHET,
  CONDITION_LABELS,
  ratchetOf,
  conditionOf,
  LINK_TIE,
  isTied,
} from "@/nodes/sequencerShared";
import { clamp } from "@/lib/math";

export type ValueRow = "velocity" | "decay" | "pitch" | "chance" | "ratchet" | "condition";
export type SequencerRow = "gate" | ValueRow;

export const VALUE_ROWS: ValueRow[] = ["velocity", "decay", "pitch", "chance", "ratchet", "condition"];
export const ALL_ROWS: SequencerRow[] = ["gate", ...VALUE_ROWS];

export interface StepRange {
  from: number; // inclusive
  to: number; // inclusive
}

export interface ValueRowSpec {
  label: string;
  min: number;
  max: number;
  // Also what Reset restores.
  defaultValue: number;
  // Bars grow from zero.
  bipolar: boolean;
  // Label rows are edited by click-cycling.
  display: "bar" | "segments" | "label";
  get: (note: MidiNoteDescriptor, stepLengthBeats: number) => number;
  set: (note: MidiNoteDescriptor, value: number, stepLengthBeats: number) => MidiNoteDescriptor;
  format: (value: number) => string;
}

export const ROW_LABELS: Record<SequencerRow, string> = {
  gate: "Gate",
  velocity: "Velocity",
  decay: "Decay",
  pitch: "Pitch",
  chance: "Chance",
  ratchet: "Ratchet",
  condition: "Condition",
};

export const ROW_SPECS: Record<ValueRow, ValueRowSpec> = {
  velocity: {
    label: "Velocity",
    min: 0,
    max: MIDI_VELOCITY_MAX,
    defaultValue: velocityToMidi(DEFAULT_VELOCITY),
    bipolar: false,
    display: "bar",
    get: (n) => velocityToMidi(n.velocity),
    set: (n, v) => ({ ...n, velocity: midiToVelocity(Math.round(v)) }),
    format: (v) => String(v),
  },
  decay: {
    label: "Decay",
    min: 0,
    max: DECAY_PERCENT_MAX,
    defaultValue: decayFractionToPercent(DEFAULT_DECAY_FRACTION),
    bipolar: false,
    display: "bar",
    get: (n, len) => decayFractionToPercent(decayFractionOf(n, len)),
    // 0.01 floor: zero gates end on note-on's sample.
    set: (n, v, len) => ({ ...n, lengthBeats: Math.max(0.01, percentToDecayFraction(Math.round(v))) * len }),
    format: (v) => `${v}%`,
  },
  pitch: {
    label: "Pitch",
    min: MIN_STEP_PITCH,
    max: MAX_STEP_PITCH,
    defaultValue: 0,
    bipolar: true,
    display: "bar",
    get: (n) => stepPitchOffsetOf(n),
    set: (n, v) => ({ ...n, pitch: FIXED_PITCH + clamp(Math.round(v), MIN_STEP_PITCH, MAX_STEP_PITCH) }),
    format: formatPitchOffset,
  },
  chance: {
    label: "Chance",
    min: 0,
    max: CHANCE_PERCENT_MAX,
    defaultValue: CHANCE_PERCENT_MAX,
    bipolar: false,
    display: "bar",
    get: (n) => chanceToPercent(chanceOf(n)),
    set: (n, v) => ({ ...n, chance: percentToChance(Math.round(v)) }),
    format: (v) => `${v}%`,
  },
  // Omitted at default, as chance is.
  ratchet: {
    label: "Ratchet",
    min: 1,
    max: MAX_RATCHET,
    defaultValue: 1,
    bipolar: false,
    display: "segments",
    get: (n) => ratchetOf(n),
    set: (n, v) => withField(n, "ratchet", clamp(Math.round(v), 1, MAX_RATCHET), 1),
    format: (v) => (v <= 1 ? "1 hit" : `${v} hits`),
  },
  condition: {
    label: "Condition",
    min: 0,
    max: CONDITION_LABELS.length - 1,
    defaultValue: 0,
    bipolar: false,
    display: "label",
    get: (n) => conditionOf(n),
    set: (n, v) => withField(n, "condition", clamp(Math.round(v), 0, CONDITION_LABELS.length - 1), 0),
    format: (v) => CONDITION_LABELS[clamp(Math.round(v), 0, CONDITION_LABELS.length - 1)],
  },
};

export interface ViewRange {
  min: number;
  max: number;
}

// Full spec range everywhere, so a drag reaches every value.
export function viewRangeFor(row: ValueRow): ViewRange {
  return { min: ROW_SPECS[row].min, max: ROW_SPECS[row].max };
}

export function fractionOf(value: number, view: ViewRange): number {
  return view.max > view.min ? clamp((value - view.min) / (view.max - view.min), 0, 1) : 0;
}

/** Value at a 0..1 height. Segments light by pointer height. */
export function valueAtFraction(row: ValueRow, f: number, view: ViewRange): number {
  const t = clamp(f, 0, 1);
  if (ROW_SPECS[row].display === "segments") return clamp(Math.ceil(t * view.max), view.min, view.max);
  return Math.round(view.min + t * (view.max - view.min));
}

// Dropped at default, keeping old steps byte-identical.
function withField(
  n: MidiNoteDescriptor,
  field: "ratchet" | "condition" | "link",
  value: number,
  fallback: number
): MidiNoteDescriptor {
  const next = { ...n };
  if (value === fallback) delete next[field];
  else next[field] = value;
  return next;
}

const EPS = 1e-6;

export function stepIndexOf(note: MidiNoteDescriptor, stepLengthBeats: number): number {
  return Math.round(note.startBeat / stepLengthBeats);
}

/** A lit step with node defaults. */
export function newStep(step: number, stepLengthBeats: number): MidiNoteDescriptor {
  return {
    pitch: FIXED_PITCH,
    startBeat: step * stepLengthBeats,
    lengthBeats: DEFAULT_DECAY_FRACTION * stepLengthBeats,
    velocity: DEFAULT_VELOCITY,
  };
}

function findAt(notes: MidiNoteDescriptor[], step: number, stepLengthBeats: number): MidiNoteDescriptor | undefined {
  return notes.find((n) => Math.abs(n.startBeat - step * stepLengthBeats) < EPS);
}

export function normalizeRange(range: StepRange, numSteps: number): StepRange {
  const lo = clamp(Math.min(range.from, range.to), 0, Math.max(0, numSteps - 1));
  const hi = clamp(Math.max(range.from, range.to), 0, Math.max(0, numSteps - 1));
  return { from: lo, to: hi };
}

function inRange(step: number, range: StepRange): boolean {
  return step >= range.from && step <= range.to;
}

/** Steps staying on keep values. */
export function paintGates(
  notes: MidiNoteDescriptor[],
  values: Map<number, boolean>,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  const next = notes.filter((n) => !values.has(stepIndexOf(n, stepLengthBeats)));
  for (const [step, on] of values) {
    if (on) next.push(findAt(notes, step, stepLengthBeats) ?? newStep(step, stepLengthBeats));
  }
  return next;
}

/** Ties step `step` into the next one, or unties it. */
export function toggleTie(notes: MidiNoteDescriptor[], step: number, stepLengthBeats: number): MidiNoteDescriptor[] {
  return notes.map((n) =>
    stepIndexOf(n, stepLengthBeats) === step ? withField(n, "link", (n.link ?? 0) === LINK_TIE ? 0 : LINK_TIE, 0) : n
  );
}

/** Writes display-unit values onto the active steps named in `values`. */
export function setRowValues(
  notes: MidiNoteDescriptor[],
  row: ValueRow,
  values: Map<number, number>,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  const spec = ROW_SPECS[row];
  return notes.map((n) => {
    const v = values.get(stepIndexOf(n, stepLengthBeats));
    return v === undefined ? n : spec.set(n, clamp(v, spec.min, spec.max), stepLengthBeats);
  });
}

// Uniform integer in [min, max], either order.
export function randomInt(min: number, max: number, rand: () => number): number {
  const lo = Math.ceil(Math.min(min, max));
  const hi = Math.floor(Math.max(min, max));
  if (hi <= lo) return lo;
  return Math.min(hi, lo + Math.floor(rand() * (hi - lo + 1)));
}

/** Rolls [min, max] on active `row` steps. */
export function randomizeRow(
  notes: MidiNoteDescriptor[],
  row: ValueRow,
  range: StepRange,
  min: number,
  max: number,
  stepLengthBeats: number,
  rand: () => number = Math.random
): MidiNoteDescriptor[] {
  const spec = ROW_SPECS[row];
  const lo = clamp(Math.min(min, max), spec.min, spec.max);
  const hi = clamp(Math.max(min, max), spec.min, spec.max);
  return notes.map((n) =>
    inRange(stepIndexOf(n, stepLengthBeats), range) ? spec.set(n, randomInt(lo, hi, rand), stepLengthBeats) : n
  );
}

/**
 * Re-rolls gates at densityPercent.
 * Kept steps retain values; new ones get defaults.
 */
export function randomizeGates(
  notes: MidiNoteDescriptor[],
  range: StepRange,
  densityPercent: number,
  stepLengthBeats: number,
  rand: () => number = Math.random
): MidiNoteDescriptor[] {
  const p = clamp(densityPercent, 0, 100) / 100;
  const values = new Map<number, boolean>();
  for (let step = range.from; step <= range.to; step++) values.set(step, rand() < p);
  return paintGates(notes, values, stepLengthBeats);
}

/**
 * Bjorklund spread: E(3, 8) is x..x..x.
 * Rotation shifts right.
 */
export function euclidPattern(hits: number, steps: number, rotation = 0): boolean[] {
  const n = Math.max(0, Math.floor(steps));
  const k = clamp(Math.floor(hits), 0, n);
  if (n === 0) return [];
  // Bresenham form, rotated so slot 0 hits.
  const base = Array.from({ length: n }, (_, i) => k > 0 && Math.floor((i * k) / n) !== Math.floor(((i - 1) * k) / n));
  if (k > 0) base[0] = true;
  const r = ((Math.floor(rotation) % n) + n) % n;
  return base.map((_, i) => base[(i - r + n) % n]);
}

/** E(hits, range) over the range, keeping values. */
export function euclidGates(
  notes: MidiNoteDescriptor[],
  range: StepRange,
  hits: number,
  rotation: number,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  const pattern = euclidPattern(hits, range.to - range.from + 1, rotation);
  const values = new Map<number, boolean>();
  pattern.forEach((on, i) => values.set(range.from + i, on));
  return paintGates(notes, values, stepLengthBeats);
}

/** Wraps `step + delta` inside the range. */
function wrapStep(step: number, delta: number, range: StepRange): number {
  const span = range.to - range.from + 1;
  return range.from + ((((step - range.from + delta) % span) + span) % span);
}

// Indices into `notes`, left to right.
function activeSlots(notes: MidiNoteDescriptor[], range: StepRange, stepLengthBeats: number) {
  return notes
    .map((n, i) => ({ i, step: stepIndexOf(n, stepLengthBeats) }))
    .filter((s) => inRange(s.step, range))
    .sort((a, b) => a.step - b.step);
}

// Slot k takes the mapped value.
function permuteValues(
  notes: MidiNoteDescriptor[],
  row: ValueRow,
  range: StepRange,
  stepLengthBeats: number,
  sourceFor: (k: number, count: number) => number
): MidiNoteDescriptor[] {
  const spec = ROW_SPECS[row];
  const slots = activeSlots(notes, range, stepLengthBeats);
  const count = slots.length;
  if (count < 2) return notes;
  const values = slots.map((s) => spec.get(notes[s.i], stepLengthBeats));
  const next = notes.slice();
  slots.forEach((s, k) => {
    next[s.i] = spec.set(notes[s.i], values[sourceFor(k, count)], stepLengthBeats);
  });
  return next;
}

/**
 * Wrapping shift. Value rows rotate among active steps.
 * The gate pattern stays put.
 */
export function shiftRow(
  notes: MidiNoteDescriptor[],
  row: SequencerRow,
  range: StepRange,
  delta: number,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  if (delta === 0 || range.to < range.from) return notes;

  if (row === "gate") {
    return notes.map((n) => {
      const step = stepIndexOf(n, stepLengthBeats);
      if (!inRange(step, range)) return n;
      return { ...n, startBeat: wrapStep(step, delta, range) * stepLengthBeats };
    });
  }

  // delta > 0 moves values right.
  return permuteValues(notes, row, range, stepLengthBeats, (k, count) => (((k - delta) % count) + count) % count);
}

/** Mirrors the range: Gate moves whole steps, a value row reverses its values. */
export function reverseRow(
  notes: MidiNoteDescriptor[],
  row: SequencerRow,
  range: StepRange,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  if (range.to <= range.from) return notes;
  if (row === "gate") {
    // Mirrored ties move to the preceding step.
    // The last step keeps its outward tie.
    const tiedAt = new Set(notes.filter((n) => isTied(n)).map((n) => stepIndexOf(n, stepLengthBeats)));
    return notes.map((n) => {
      const step = stepIndexOf(n, stepLengthBeats);
      if (!inRange(step, range)) return n;
      const to = range.from + range.to - step;
      const tied = to < range.to ? tiedAt.has(step - 1) : tiedAt.has(range.to);
      return withField({ ...n, startBeat: to * stepLengthBeats }, "link", tied ? LINK_TIE : 0, 0);
    });
  }
  return permuteValues(notes, row, range, stepLengthBeats, (k, count) => count - 1 - k);
}

/**
 * Gate: flips steps. Values mirror around mid-range.
 * Pitch mirrors around 0.
 */
export function invertRow(
  notes: MidiNoteDescriptor[],
  row: SequencerRow,
  range: StepRange,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  if (row === "gate") {
    const values = new Map<number, boolean>();
    for (let step = range.from; step <= range.to; step++) values.set(step, findAt(notes, step, stepLengthBeats) == null);
    return paintGates(notes, values, stepLengthBeats);
  }
  const spec = ROW_SPECS[row];
  const mirror = (v: number) => (spec.bipolar ? -v : spec.min + spec.max - v);
  return notes.map((n) =>
    inRange(stepIndexOf(n, stepLengthBeats), range) ? spec.set(n, mirror(spec.get(n, stepLengthBeats)), stepLengthBeats) : n
  );
}

/** Turns every step in range off. */
export function clearRange(notes: MidiNoteDescriptor[], range: StepRange, stepLengthBeats: number): MidiNoteDescriptor[] {
  return notes.filter((n) => !inRange(stepIndexOf(n, stepLengthBeats), range));
}

/**
 * Copied range. Decay is a step fraction.
 * So gate shape survives other Rates.
 */
export interface StepClip {
  length: number;
  steps: { offset: number; note: MidiNoteDescriptor; decayFraction: number }[];
}

export function copyRange(notes: MidiNoteDescriptor[], range: StepRange, stepLengthBeats: number): StepClip {
  const steps = notes
    .filter((n) => inRange(stepIndexOf(n, stepLengthBeats), range))
    .map((n) => ({
      offset: stepIndexOf(n, stepLengthBeats) - range.from,
      note: { ...n, startBeat: 0 },
      decayFraction: n.lengthBeats / stepLengthBeats,
    }))
    .sort((a, b) => a.offset - b.offset);
  return { length: range.to - range.from + 1, steps };
}

/**
 * Copies the range to just after itself, never wrapping.
 * The copy is clipped at the last step.
 * Null when the range already ends on the last step.
 */
export function duplicateRange(
  notes: MidiNoteDescriptor[],
  range: StepRange,
  numSteps: number,
  stepLengthBeats: number
): { notes: MidiNoteDescriptor[]; numSteps: number; copied: StepRange } | null {
  const at = range.to + 1;
  if (at >= numSteps) return null;
  const copied: StepRange = { from: at, to: Math.min(numSteps - 1, at + range.to - range.from) };
  const clip = copyRange(notes, range, stepLengthBeats);
  const next = notes.filter((n) => !inRange(stepIndexOf(n, stepLengthBeats), copied));
  for (const s of clip.steps) {
    const step = at + s.offset;
    if (step > copied.to) continue;
    next.push({ ...s.note, startBeat: step * stepLengthBeats, lengthBeats: Math.max(0.01, s.decayFraction) * stepLengthBeats });
  }
  return { notes: next, numSteps, copied };
}

/** Next or previous condition, wrapping. */
export function cycleCondition(note: MidiNoteDescriptor, dir: 1 | -1): number {
  const count = CONDITION_LABELS.length;
  return (conditionOf(note) + dir + count) % count;
}

/**
 * Pastes at `at`, cut off at the last step.
 * Covered steps are replaced, so empty slots clear.
 * Null when `at` is past the end.
 */
export function pasteClip(
  notes: MidiNoteDescriptor[],
  clip: StepClip,
  at: number,
  numSteps: number,
  stepLengthBeats: number
): { notes: MidiNoteDescriptor[]; pasted: StepRange } | null {
  if (at < 0 || at >= numSteps || clip.length <= 0) return null;
  const pasted: StepRange = { from: at, to: Math.min(numSteps - 1, at + clip.length - 1) };
  const next = notes.filter((n) => !inRange(stepIndexOf(n, stepLengthBeats), pasted));
  for (const s of clip.steps) {
    const step = at + s.offset;
    if (step > pasted.to) continue;
    next.push({ ...s.note, startBeat: step * stepLengthBeats, lengthBeats: Math.max(0.01, s.decayFraction) * stepLengthBeats });
  }
  return { notes: next, pasted };
}
