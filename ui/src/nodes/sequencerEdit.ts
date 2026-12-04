/**
 * Pure pattern edits behind SequencerNode.tsx's step lane and
 * SequencerEditor.tsx: gate paint, per-row Randomize, Euclid, Shift,
 * Reverse, Invert, Clear and Copy/Paste over a step range. Every function
 * takes the node's notes and returns a new array for one setSequencerSteps
 * call (one undo step). Nothing here touches the backend; the processor
 * only ever sees the resulting notes.
 *
 * A row is one of the step lanes the node shows: Gate (step on/off) or one
 * per-step value (Velocity, Decay, Pitch, Chance, Ratchet, Condition).
 * Values are handled in
 * display units (MIDI velocity, percent, semitones) so fields, bars and the
 * stored note fields convert in one place (ROW_SPECS).
 *
 * Value rows only touch active steps: an inactive step holds no value.
 * Shift and Reverse on a value row move the values among the active steps
 * in the range, gates staying put. On the Gate row they move whole steps,
 * all values with them. Both wrap inside the range.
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
  clamp,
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
  // A fresh step's value, and what double-click or Reset restores.
  defaultValue: number;
  // Bars grow from the zero line instead of the bottom.
  bipolar: boolean;
  // How a cell draws: a bar, stacked hit segments, or a text label. A
  // label row is edited by clicking (cycle) rather than drawing.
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
    // 0.01 floor: a zero gate would end on its own note-on's sample.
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
  // Ratchet and Condition are left off the note when at their default,
  // the same "absent means default" rule chance follows on the backend.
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

// Sets an optional integer field, dropping it at its default so an
// untouched step stays byte-identical to one saved before the field.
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

/** A freshly lit step: the node's defaults, the same as a click on its gate. */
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

/** Sets every step in `values` on or off. A step that stays on keeps its values. */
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

// A uniform integer in [min, max] (either order), from a 0..1 source.
export function randomInt(min: number, max: number, rand: () => number): number {
  const lo = Math.ceil(Math.min(min, max));
  const hi = Math.floor(Math.max(min, max));
  if (hi <= lo) return lo;
  return Math.min(hi, lo + Math.floor(rand() * (hi - lo + 1)));
}

/** Rolls a fresh value in [min, max] for every active step of `row` in range. */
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
 * Re-rolls the on/off state of every step in range: each step is on with
 * probability densityPercent/100. A step that stays on keeps its values; a
 * newly lit one gets the node's own defaults, same as ticking its switch.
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
 * Bjorklund's even spread of `hits` onsets over `steps` slots, as the
 * Euclidean rhythm literature writes it: E(3, 8) is x..x..x. Rotation moves
 * the whole pattern right by that many slots. Pure, exposed for tests.
 */
export function euclidPattern(hits: number, steps: number, rotation = 0): boolean[] {
  const n = Math.max(0, Math.floor(steps));
  const k = clamp(Math.floor(hits), 0, n);
  if (n === 0) return [];
  // Bresenham form: slot i is a hit when floor(i*k/n) steps up. The same
  // necklace as Bjorklund's recursion, rotated so slot 0 is a hit.
  const base = Array.from({ length: n }, (_, i) => k > 0 && Math.floor((i * k) / n) !== Math.floor(((i - 1) * k) / n));
  if (k > 0) base[0] = true;
  const r = ((Math.floor(rotation) % n) + n) % n;
  return base.map((_, i) => base[(i - r + n) % n]);
}

/** Lays E(hits, range length) over the range. Steps that stay on keep their values. */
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

// Active steps in range, left to right, as indices into `notes`.
function activeSlots(notes: MidiNoteDescriptor[], range: StepRange, stepLengthBeats: number) {
  return notes
    .map((n, i) => ({ i, step: stepIndexOf(n, stepLengthBeats) }))
    .filter((s) => inRange(s.step, range))
    .sort((a, b) => a.step - b.step);
}

// Rewrites the value row so slot k takes the value the mapping picks.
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
 * Lateral shift by `delta` steps (negative = left), wrapping inside the
 * range. Gate moves whole steps. A value row rotates its values among the
 * active steps in range, so the on/off pattern stays exactly where it is.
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

  // Value from k - delta lands on slot k: delta > 0 moves values right.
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
    // A tie joins a step to the one after it, so a mirror moves it to the
    // step before: a -> a+1 becomes mirror(a+1) -> mirror(a). Moving the
    // link with its note would point every tie the wrong way. The range's
    // last step ties outward, so it keeps that position's own tie.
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
 * Gate: every step in range flips on or off, a lit one getting defaults.
 * A value row mirrors each value around the middle of its range; Pitch,
 * being bipolar, mirrors around 0.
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
 * A copied range: its length in steps and each lit step at its offset.
 * Decay is kept as a fraction of a step, so a paste into a node at another
 * Rate keeps each gate's shape.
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
 * Lands the clip at step `at`, wrapping past the pattern's end. Every step
 * the clip covers is replaced, lit or not, so an empty clip slot clears.
 */
export function pasteClip(
  notes: MidiNoteDescriptor[],
  clip: StepClip,
  at: number,
  numSteps: number,
  stepLengthBeats: number
): MidiNoteDescriptor[] {
  if (numSteps <= 0 || clip.length <= 0) return notes;
  const covered = new Set<number>();
  for (let k = 0; k < Math.min(clip.length, numSteps); k++) covered.add((at + k) % numSteps);
  const next = notes.filter((n) => !covered.has(stepIndexOf(n, stepLengthBeats)));
  for (const s of clip.steps) {
    if (s.offset >= numSteps) continue;
    const step = (at + s.offset) % numSteps;
    next.push({ ...s.note, startBeat: step * stepLengthBeats, lengthBeats: Math.max(0.01, s.decayFraction) * stepLengthBeats });
  }
  return next;
}
