/**
 * Chord node ids and tables, hand-synced with ChordShapes.h
 * and ChordProcessor.h. Naming runs only here.
 */
import { NOTE_NAMES } from "@/lib/format";
import { SCALE_INTERVALS, CUSTOM_SCALE_INDEX } from "@/nodes/scaleFitShared";

export const PARAM = {
  mode: 1,
  shape: 2,
  root: 3,
  scale: 4,
  size: 5,
  stack: 6,
  learnMask: 7,
  inversion: 8,
  voicing: 9,
  bass: 10,
  omit: 11,
  smooth: 12,
  center: 13,
  input: 14,
  strum: 15,
  direction: 16,
  tilt: 17,
  humanize: 18,
  seed: 19,
  prog: 20,
  length: 21,
  step: 22,
  advance: 23,
  anchor: 24,
  onChange: 25,
  quantize: 26,
  shift: 27,
  register: 28,
  offset: 29,
  clockFrom: 30,
} as const;

export const SLOT = { degree: 0, alter: 1, chord: 2, inversion: 3, beats: 4, mask: 5 } as const;
export type SlotField = keyof typeof SLOT;
export const NUM_SLOTS = 8;
export const slotParamId = (slot: number, field: SlotField) => 40 + 8 * slot + SLOT[field];

export const MODE = { shape: 0, scale: 1, learn: 2 } as const;
export const ADVANCE = { step: 0, note: 1, clock: 2, keys: 3 } as const;
export const REGISTER = { input: 0, fixed: 1 } as const;
const DIRECTION_RANDOM = 3;

export const LEARN_OFF = -2;
export const LEARN_MAIN = -1;
export const DEFAULT_LEARN_MASK = (1 << 0) | (1 << 4) | (1 << 7);

const SHAPES: readonly (readonly number[])[] = [
  [0, 4, 7], [0, 3, 7], [0, 7, 12], [0, 2, 7], [0, 5, 7], [0, 3, 6], [0, 4, 8],
  [0, 4, 7, 9], [0, 3, 7, 9], [0, 4, 7, 10], [0, 4, 7, 11], [0, 3, 7, 10], [0, 3, 6, 10], [0, 3, 6, 9],
  [0, 4, 7, 14], [0, 4, 7, 10, 14], [0, 4, 7, 11, 14], [0, 3, 7, 10, 14], [0, 3, 7, 10, 14, 17],
  [0, 4, 10, 14, 21], [0, 4, 7, 10, 15],
];
const ALTERED_MAJOR = [0, 10, 16, 16, 16];
const ALTERED_SHARP = [5, 13, 13, 13, 13];
// Natural Minor, then Phrygian.
const BORROWED_SCALES = [5, 2];
const STACKS = [
  [0, 2, 4, 6, 8, 10, 12],
  [0, 1, 4, 6, 8, 10, 12],
  [0, 3, 4, 6, 8, 10, 12],
  [0, 3, 6, 9, 12, 15, 18],
];
export const SLOT_CHORD_AUTO = 0;
export const SLOT_CHORD_LEARNED = SHAPES.length + 1;
export const SLOT_CHORD_REST = SHAPES.length + 2;

// Scale Fit's list without Custom.
const CHORD_SCALES = SCALE_INTERVALS.filter((_, i) => i !== CUSTOM_SCALE_INDEX) as number[][];

const mod = (a: number, m: number) => ((a % m) + m) % m;
const pc = (p: number) => mod(p, 12);
const FLAT_NAMES = ["C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"];
const ROMAN = ["I", "II", "III", "IV", "V", "VI", "VII"];

export interface ChordSlot {
  degree: number;
  alter: number;
  chord: number;
  inversion: number;
  halves: number;
  mask: number;
}

export interface ChordSettings {
  mode: number;
  shape: number;
  root: number;
  scale: number;
  size: number;
  stack: number;
  learnMask: number;
  prog: boolean;
  length: number;
  step: number;
  advance: number;
  anchorInput: boolean;
  shift: number;
  slots: ChordSlot[];
}

export function readSettings(params: readonly { id: number; value: number }[]): ChordSettings {
  const byId = new Map(params.map((p) => [p.id, Math.round(p.value)]));
  const v = (id: number, fallback = 0) => byId.get(id) ?? fallback;
  return {
    mode: v(PARAM.mode, MODE.scale),
    shape: v(PARAM.shape, 10),
    root: v(PARAM.root),
    scale: v(PARAM.scale),
    size: v(PARAM.size, 1),
    stack: v(PARAM.stack),
    learnMask: v(PARAM.learnMask, DEFAULT_LEARN_MASK),
    prog: v(PARAM.prog) !== 0,
    length: Math.max(1, Math.min(NUM_SLOTS, v(PARAM.length, 4))),
    step: v(PARAM.step, 1),
    advance: v(PARAM.advance),
    anchorInput: v(PARAM.anchor) !== 0,
    shift: v(PARAM.shift),
    slots: Array.from({ length: NUM_SLOTS }, (_, n) => ({
      degree: v(slotParamId(n, "degree"), 1),
      alter: v(slotParamId(n, "alter")),
      chord: v(slotParamId(n, "chord")),
      inversion: v(slotParamId(n, "inversion")),
      halves: v(slotParamId(n, "beats"), 8),
      mask: v(slotParamId(n, "mask"), DEFAULT_LEARN_MASK),
    })),
  };
}

interface Key {
  tones: number[];
  root: number;
}

const keyOf = (s: ChordSettings, keyRoot: number): Key => ({
  tones: CHORD_SCALES[Math.max(0, Math.min(CHORD_SCALES.length - 1, s.scale))] ?? [0],
  root: keyRoot >= 0 ? keyRoot : mod(s.root, 12),
});
const degreeOffset = (key: Key, j: number) => 12 * Math.floor(j / key.tones.length) + key.tones[mod(j, key.tones.length)];

function snapDegree(pitch: number, key: Key): { degree: number; tonic: number } {
  const base = Math.floor((pitch - key.root) / 12) * 12 + key.root;
  let best = { c: pitch, d: Infinity, degree: 0, tonic: base };
  for (let o = -1; o <= 1; o++)
    key.tones.forEach((t, i) => {
      const c = base + o * 12 + t;
      const d = Math.abs(c - pitch);
      if (d < best.d || (d === best.d && c < best.c)) best = { c, d, degree: i, tonic: base + o * 12 };
    });
  return { degree: best.degree, tonic: best.tonic };
}

const maskIntervals = (mask: number) => Array.from({ length: 24 }, (_, b) => b).filter((b) => (mask >> b) & 1);

function stackFrom(key: Key, degree: number, s: ChordSettings): number[] {
  const st = STACKS[Math.max(0, Math.min(3, s.stack))];
  const base = degreeOffset(key, degree);
  return st.slice(0, Math.max(0, Math.min(4, s.size)) + 3).map((k) => degreeOffset(key, degree + k) - base);
}

function alteredStack(key: Key, degree: number, root: number, alter: number, s: ChordSettings): readonly number[] {
  const rel = mod(root - key.root, 12);
  const home = key.tones.indexOf(rel);
  if (home >= 0) return stackFrom(key, home, s);
  const size = Math.max(0, Math.min(4, s.size));
  if (alter > 0) return s.stack !== 0 ? stackFrom(key, degree, s) : SHAPES[ALTERED_SHARP[size]];
  for (const scale of BORROWED_SCALES) {
    const tones = CHORD_SCALES[scale];
    const i = tones.indexOf(rel);
    if (i >= 0) return stackFrom({ tones, root: key.root }, i, s);
  }
  return SHAPES[ALTERED_MAJOR[size]];
}

// Named by pitch classes, like most chord charts.
export function qualityName(intervals: readonly number[]): string {
  const set = new Set(intervals.map(pc));
  const h = (x: number) => set.has(x);
  if (set.size <= 1) return "";
  if (set.size === 2 && h(7)) return "5";
  const maj = h(4);
  const min = !maj && h(3);
  const sus2 = !maj && !min && h(2);
  const sus4 = !maj && !min && !sus2 && h(5);
  const b5 = !h(7) && h(6);
  const s5 = !h(7) && !b5 && h(8) && maj;
  const M7 = h(11);
  const d7 = h(10);
  const has7 = M7 || d7;
  if (min && b5) return d7 ? "m7b5" : h(9) ? "dim7" : "dim";
  if (s5 && !has7) return "aug";
  const n9 = !sus2 && h(2);
  const n11 = !sus4 && h(5);
  const n13 = has7 && h(9);
  let s = min ? "m" : "";
  if (has7) {
    const ext = n13 ? "13" : n11 && (maj || min) ? "11" : n9 ? "9" : "7";
    s += M7 ? (min ? `(maj${ext})` : `maj${ext}`) : ext;
  } else if (h(9)) s += "6";
  if (sus2) s += "sus2";
  if (sus4) s += "sus4";
  if (!has7 && n9) s += "add9";
  if (!has7 && n11) s += "add11";
  if (h(1)) s += "b9";
  if (maj && h(3)) s += "#9";
  if (s5 && has7) s += "#5";
  if (b5 && !min) s += "b5";
  return s;
}

function roman(index: number, quality: string, alter: number): string {
  const r = ROMAN[index];
  const a = alter < 0 ? "b".repeat(-alter) : "#".repeat(alter);
  if (quality === "dim") return `${a}${r.toLowerCase()}°`;
  if (quality === "m7b5") return `${a}${r.toLowerCase()}ø7`;
  if (quality === "dim7") return `${a}${r.toLowerCase()}°7`;
  if (quality.startsWith("m") && !quality.startsWith("maj")) return a + r.toLowerCase() + quality.slice(1);
  return a + r + quality;
}

export interface SlotLabel {
  roman: string;
  name: string;
  rest: boolean;
}

// Mirrors chordBase in ChordEngine.cpp for slot n.
export function slotLabel(s: ChordSettings, n: number, input: number, keyRoot = -1): SlotLabel {
  const key = keyOf(s, keyRoot);
  const sl = s.slots[n];
  let degree: number;
  let root: number;
  if (s.advance === ADVANCE.keys || !s.anchorInput) {
    degree = sl.degree - 1 + s.shift;
    root = key.root + degreeOffset(key, degree) + sl.alter;
  } else {
    const snapped = snapDegree(input, key);
    degree = snapped.degree + sl.degree - 1 + s.shift;
    root = snapped.tonic + degreeOffset(key, degree) + sl.alter;
  }
  if (sl.chord === SLOT_CHORD_REST) return { roman: "Rest", name: "", rest: true };

  let intervals: readonly number[];
  if (sl.chord === SLOT_CHORD_LEARNED) intervals = maskIntervals(sl.mask);
  else if (sl.chord !== SLOT_CHORD_AUTO) intervals = SHAPES[sl.chord - 1] ?? [0];
  else if (s.mode === MODE.shape) intervals = SHAPES[s.shape] ?? [0];
  else if (s.mode === MODE.learn) intervals = maskIntervals(s.learnMask);
  else if (sl.alter !== 0) intervals = alteredStack(key, degree, root, sl.alter, s);
  else intervals = stackFrom(key, degree, s);

  const quality = qualityName(intervals.length ? intervals : [0]);
  const L = key.tones.length;
  const index = mod(degree, L);
  return {
    roman: L === 7 ? roman(index, quality, sl.alter) : `${sl.alter < 0 ? "b".repeat(-sl.alter) : "#".repeat(sl.alter)}${index + 1}`,
    name: (sl.alter < 0 ? FLAT_NAMES : NOTE_NAMES)[pc(root)] + quality,
    rest: false,
  };
}

// The sounding chord, with a slash bass.
export function chordName(root: number, pitches: readonly number[]): string {
  if (root < 0 || pitches.length === 0) return "";
  const name = NOTE_NAMES[pc(root)] + qualityName(pitches.map((p) => p - root));
  const low = Math.min(...pitches);
  return pc(low) === pc(root) ? name : `${name}/${NOTE_NAMES[pc(low)]}`;
}

// Slot Degree labels for the current scale.
// Degrees past its size wrap to the next octave.
export function degreeLabels(s: ChordSettings): string[] {
  const count = CHORD_SCALES[Math.max(0, Math.min(CHORD_SCALES.length - 1, s.scale))]?.length ?? 7;
  const name = (i: number) => (count === 7 ? ROMAN[i] : String(i + 1));
  return Array.from({ length: 12 }, (_, i) => (i < count ? name(i) : `${i + 1}=${name(i % count)}`));
}

// Clock order from Step, as clockPosition.
export function clockOrder(s: ChordSettings): number[] {
  return Array.from({ length: s.length }, (_, k) => mod(s.step - 1 + k, s.length));
}

export const learnIntervalName = (bit: number) =>
  ["1", "b2", "2", "b3", "3", "4", "#4", "5", "b6", "6", "b7", "7", "8", "b9", "9", "#9", "10", "11", "#11", "12", "b13", "13", "b14", "14"][bit];

const PROG_OFF = "Unused while Prog is off";

// Why a control cannot sound now, or undefined.
// Mirrors ChordEngine.cpp audible().
export function deadReason(id: number, s: ChordSettings, value: (id: number) => number): string | undefined {
  switch (id) {
    case PARAM.root:
    case PARAM.scale:
    case PARAM.shift:
      return s.mode !== MODE.scale && !s.prog ? "Unused: Shape and Learn need no key without Prog" : undefined;
    case PARAM.length:
    case PARAM.step:
    case PARAM.advance:
      return s.prog ? undefined : PROG_OFF;
    case PARAM.anchor:
      if (!s.prog) return PROG_OFF;
      return s.advance === ADVANCE.keys ? "Unused: Keys always anchors to the key" : undefined;
    case PARAM.clockFrom:
      if (!s.prog) return PROG_OFF;
      return s.advance === ADVANCE.clock ? undefined : "Unused: only Clock advance counts beats";
    case PARAM.register:
    case PARAM.center:
    case PARAM.offset:
      return value(PARAM.smooth) < 0.5 ? "Unused while Smooth is off" : undefined;
    case PARAM.direction:
      return value(PARAM.strum) > 0 ? undefined : "Unused while Strum is 0 ms";
    case PARAM.seed:
      return value(PARAM.humanize) > 0 || Math.round(value(PARAM.direction)) === DIRECTION_RANDOM
        ? undefined
        : "Unused: Humanize is 0 and Direction is not Random";
  }
  if (id < slotParamId(0, "degree")) return undefined;
  if (!s.prog) return PROG_OFF;
  if ((id - slotParamId(0, "degree")) % 8 === SLOT.beats && s.advance !== ADVANCE.clock)
    return "Unused: only Clock advance uses Beats";
  return undefined;
}
