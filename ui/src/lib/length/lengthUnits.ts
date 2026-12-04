/**
 * Shared tempo-length constants for LengthField and NoteLengthMenu — the two
 * primitives every "pick a musical length" control in the app should route
 * through instead of a raw <input type="number"> or a generic <Select>.
 *
 * Loom is 4/4-only throughout (see BeatIndicator.tsx's own comment), so
 * "bar = 4 beats" is a safe constant here, not a derived time signature.
 */
export const BEATS_PER_BAR = 4;
export const SIXTEENTHS_PER_BEAT = 4;
export const SIXTEENTHS_PER_BAR = BEATS_PER_BAR * SIXTEENTHS_PER_BEAT;
export const SIXTEENTH_BEATS = 1 / SIXTEENTHS_PER_BEAT;

// Matches every backend beatsPerDivision table exactly (DelayProcessor.cpp,
// LfoProcessor.cpp, NoiseModulatorProcessor.cpp, EnvelopeProcessor.cpp,
// CurveLfoProcessor.cpp) — values and order. A stepped param's raw value is
// an index into this array, never a beat count directly.
export const NOTE_DIVISIONS_BEATS = [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64];
export const NOTE_DIVISION_LABELS = ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"];

// Matches DelayProcessor.h's NoteMod enum order (Straight, Dotted, Triplet)
// — reused by any future node's own mod param, same order.
export const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];
// Suffix appended to a division label in a compact readout, e.g. "1/4." or
// "1/4t" — distinct from the wider per-button labels below, which need to
// stand alone rather than read as a suffix.
export const NOTE_MOD_SUFFIXES = ["", ".", "t"];
export const NOTE_MOD_BUTTON_LABELS = ["N", ".", "T"];
export const NOTE_MOD_TITLES = ["Straight", "Dotted", "Triplet"];
