/**
 * Drum Synth Types, hand-synced with DrumSynthLayout.h.
 * Knob names, ranges and tapers come from the params.
 */

export const PARAM = {
  type: 1,
  level: 2,
  pan: 3,
  velocity: 4,
  root: 5,
  listen: 6,
  keyTrack: 7,
  tune: 8,
  voices: 9,
  bendRange: 10,
  chokeNote: 11,
} as const;

export interface DrumTypeSpec {
  name: string;
  algorithm: string;
  root: number;
  voices: number;
  keyTrack: number;
  knobs: number;
}

// Index order is the saved Type value.
export const DRUM_TYPES: readonly DrumTypeSpec[] = [
  { name: "Kick", algorithm: "Sine with pitch drop", root: 36, voices: 1, keyTrack: 1, knobs: 8 },
  { name: "Snare", algorithm: "Two drum modes plus snappy noise", root: 38, voices: 2, keyTrack: 0.5, knobs: 8 },
  { name: "Clap", algorithm: "Noise bursts through a band-pass", root: 39, voices: 2, keyTrack: 0, knobs: 6 },
  { name: "Rim", algorithm: "Two short resonant modes", root: 37, voices: 2, keyTrack: 0.5, knobs: 6 },
  { name: "Hat", algorithm: "Six squares, band-pass, high-pass", root: 42, voices: 1, keyTrack: 0, knobs: 6 },
  { name: "Cymbal", algorithm: "Six squares, two bands, two decays", root: 49, voices: 4, keyTrack: 0, knobs: 7 },
  { name: "Tom", algorithm: "Sine and fifth with skin noise", root: 45, voices: 2, keyTrack: 1, knobs: 7 },
  { name: "Cowbell", algorithm: "Two squares through a band-pass", root: 56, voices: 2, keyTrack: 1, knobs: 6 },
];

export const soundParamId = (type: number, local: number) => 100 + 16 * type + local;

export function drumTypeOf(params: readonly { id: number; value: number }[]): number {
  const v = Math.round(params.find((p) => p.id === PARAM.type)?.value ?? 0);
  return Math.max(0, Math.min(DRUM_TYPES.length - 1, v));
}
