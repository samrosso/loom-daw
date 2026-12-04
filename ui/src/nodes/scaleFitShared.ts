/**
 * Shared constants/helpers for the bespoke ScaleFitNode (ui/src/nodes/
 * ScaleFitNode.tsx). ScaleFit renders bespoke rather than through
 * DeviceNode's generic path only because the Custom scale needs a
 * one-octave keyboard strip to edit its note set. Root and Degrees still go
 * through the shared ParamKnob.
 *
 * Param ids and the Scale ordering are hand-synced to
 * Source/Nodes/ScaleFitProcessor.h (no shared schema - see AGENTS.md's
 * ui/src/types.ts gotcha). SCALE_INTERVALS mirrors that file's
 * scaleIntervals() switch.
 */

export const ROOT_PARAM_ID = 1;
export const SCALE_PARAM_ID = 2;
export const CUSTOM_MASK_PARAM_ID = 3;
export const SNAP_PARAM_ID = 4;
export const DEGREES_PARAM_ID = 5;

// ScaleFitProcessor::SnapMode order.
export const SNAP_LABELS = ["Nearest", "Up", "Down", "Filter"];

// ScaleFitProcessor::maxDegreeShift. Labels run -14 .. +14, the order a
// stepped param's options are listed in (rangeStart up).
export const MAX_DEGREE_SHIFT = 14;
export const DEGREE_LABELS = Array.from({ length: MAX_DEGREE_SHIFT * 2 + 1 }, (_, i) => {
  const shift = i - MAX_DEGREE_SHIFT;
  return shift > 0 ? `+${shift}` : String(shift);
});

// Scale::Custom. Scales added later sit after it, at 12 and up.
export const CUSTOM_SCALE_INDEX = 11;

// ScaleFitProcessor::customMaskAllNotes - every one of the 12 semitones on.
export const CUSTOM_MASK_ALL_NOTES = 0xfff;

// Index-positional, matching ScaleFitProcessor.h's Scale enum and
// DeviceNode.tsx's STEPPED_OPTION_LABELS["scaleFit"]["Scale"].
export const SCALE_LABELS = [
  "Major",
  "Dorian",
  "Phrygian",
  "Lydian",
  "Mixolydian",
  "Natural Minor",
  "Locrian",
  "Harmonic Minor",
  "Major Pentatonic",
  "Minor Pentatonic",
  "Chromatic",
  "Custom",
  "Melodic Minor",
  "Harmonic Major",
  "Blues",
  "Whole Tone",
  "Diminished",
  "Hirajoshi",
  "In",
  "Yo",
  "Iwato",
  "Kumoi",
];

// Semitone offsets from the root, ascending, one octave - a direct mirror
// of ScaleFitProcessor.cpp's presetScaleMask(), indexed by Scale. Index 11
// (Custom) is null: its notes come from the live mask. Used to seed the
// mask when the user switches Scale to Custom.
export const SCALE_INTERVALS: (number[] | null)[] = [
  [0, 2, 4, 5, 7, 9, 11], // Major
  [0, 2, 3, 5, 7, 9, 10], // Dorian
  [0, 1, 3, 5, 7, 8, 10], // Phrygian
  [0, 2, 4, 6, 7, 9, 11], // Lydian
  [0, 2, 4, 5, 7, 9, 10], // Mixolydian
  [0, 2, 3, 5, 7, 8, 10], // Natural Minor
  [0, 1, 3, 5, 6, 8, 10], // Locrian
  [0, 2, 3, 5, 7, 8, 11], // Harmonic Minor
  [0, 2, 4, 7, 9], // Major Pentatonic
  [0, 3, 5, 7, 10], // Minor Pentatonic
  [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11], // Chromatic
  null, // Custom
  [0, 2, 3, 5, 7, 9, 11], // Melodic Minor
  [0, 2, 4, 5, 7, 8, 11], // Harmonic Major
  [0, 3, 5, 6, 7, 10], // Blues
  [0, 2, 4, 6, 8, 10], // Whole Tone
  [0, 2, 3, 5, 6, 8, 9, 11], // Diminished (whole-half)
  [0, 2, 3, 7, 8], // Hirajoshi
  [0, 1, 5, 7, 8], // In
  [0, 2, 5, 7, 9], // Yo
  [0, 1, 5, 6, 10], // Iwato
  [0, 2, 3, 7, 9], // Kumoi
];

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

export function maskFromIntervals(intervals: number[]): number {
  return intervals.reduce((mask, offset) => mask | (1 << offset), 0);
}

export function noteInMask(mask: number, offset: number): boolean {
  return (mask & (1 << offset)) !== 0;
}

export function toggleBit(mask: number, offset: number): number {
  return mask ^ (1 << offset);
}

// The note name for `offset` semitones above `root` (0 = C .. 11 = B) -
// what a keyboard-strip key is labelled with, so the strip reads as a
// keyboard starting on the root note.
export function noteNameForOffset(root: number, offset: number): string {
  return NOTE_NAMES[(((root + offset) % 12) + 12) % 12];
}
