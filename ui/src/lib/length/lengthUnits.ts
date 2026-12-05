/**
 * Shared constants for LengthField and NoteLengthMenu.
 * Loom is 4/4 only, so a bar is 4 beats.
 */
export const BEATS_PER_BAR = 4;
export const SIXTEENTHS_PER_BEAT = 4;
export const SIXTEENTHS_PER_BAR = BEATS_PER_BAR * SIXTEENTHS_PER_BEAT;
export const SIXTEENTH_BEATS = 1 / SIXTEENTHS_PER_BEAT;

// Must match every backend beatsPerDivision table, values and order.
// Stepped params hold an index, never beats.
export const NOTE_DIVISIONS_BEATS = [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64];
export const NOTE_DIVISION_LABELS = ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"];

// Same order as the NoteMod enum in DelayProcessor.h.
export const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];
// Compact readout suffix, e.g. "1/4." or "1/4t".
export const NOTE_MOD_SUFFIXES = ["", ".", "t"];
export const NOTE_MOD_BUTTON_LABELS = ["N", ".", "T"];
export const NOTE_MOD_TITLES = ["Straight", "Dotted", "Triplet"];
