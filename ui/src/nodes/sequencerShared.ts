/**
 * Geometry/data helpers for SequencerNode — a single-pitch step gate
 * sequencer (Source/Nodes/SequencerProcessor.h). Split out from the
 * component file the same way pianoRollShared.tsx is split from
 * PianoRollNode.tsx, even though nothing else consumes this yet — keeps the
 * "beats per step" arithmetic in one place rather than scattered through
 * the component's JSX.
 */
import type { MidiNoteDescriptor } from "@/types";
import { NOTE_DIVISIONS_BEATS } from "@/lib/length/lengthUnits";
import { CUSTOM_SCALE_INDEX, SCALE_INTERVALS, SCALE_LABELS as SCALE_FIT_SCALE_LABELS } from "@/nodes/scaleFitShared";

// Rate pass: a step's own length is now a live per-node value (the Rate
// param, indexing NOTE_DIVISIONS_BEATS — see RATE_PARAM_ID below), not a
// fixed constant. This is only the BACK-COMPAT default (index 1 in
// NOTE_DIVISIONS_BEATS = 0.25 beats, a sixteenth note at 4/4) — matches
// Source/Nodes/SequencerProcessor.h's own defaultRateDivisionIndex exactly,
// so a project saved before Rate existed still sounds identical to before.
// Also matches pianoRollShared.tsx's own STEPS_PER_BEAT, so a Sequencer at
// its default rate and a Piano Roll node feel like the same grid resolution.
export const DEFAULT_STEP_LENGTH_BEATS = 0.25;

export const DEFAULT_STEP_COUNT = 16;
export const MIN_STEPS = 1;
export const MAX_STEPS = 64;

// Source/Nodes/SequencerProcessor.h's node-level param ids.
export const KEY_PARAM_ID = 1;
export const OCTAVE_PARAM_ID = 2;
export const VELOCITY_MOD_PARAM_ID = 3;
export const DECAY_MOD_PARAM_ID = 4;
export const RATE_PARAM_ID = 5;
export const ONE_SHOT_PARAM_ID = 6;
export const PITCH_MOD_PARAM_ID = 7;
export const CHANCE_MOD_PARAM_ID = 8;
export const SEED_PARAM_ID = 9;
// Groove pass, SequencerProcessor.h's groove DESIGN NOTE.
export const SWING_PARAM_ID = 10;
export const DIRECTION_PARAM_ID = 11;
export const SCALE_PARAM_ID = 12;

// SequencerProcessor::Direction order.
export const DIRECTION_LABELS = ["Forward", "Reverse", "Ping-Pong", "Random"];
export const DIRECTION_FORWARD = 0;

// SequencerProcessor's Scale choices: Off, then every ScaleFit scale but
// Custom, in ScaleFit's own index order (scaleChoiceTable there).
export const SCALE_CHOICES: (number | null)[] = [null, ...SCALE_INTERVALS.map((_, i) => i).filter((i) => i !== CUSTOM_SCALE_INDEX)];
export const SCALE_CHOICE_LABELS = SCALE_CHOICES.map((i) => (i === null ? "Off" : SCALE_FIT_SCALE_LABELS[i]));

// A Scale choice's pitch classes relative to the root, or null for Off.
export function scaleIntervalsForChoice(choice: number | undefined): number[] | null {
  const index = SCALE_CHOICES[Math.round(choice ?? 0)];
  return index == null ? null : SCALE_INTERVALS[index];
}

// ScaleFitProcessor::fitPitch with Snap Nearest: the closest scale tone to
// a semitone offset above the root, the lower one on a tie. The lane draws
// this as the sounding pitch over the raw value.
export function snapOffset(offset: number, intervals: number[] | null): number {
  if (!intervals || intervals.length === 0) return offset;
  const pc = ((offset % 12) + 12) % 12;
  for (let d = 0; d <= 6; d++) {
    if (intervals.includes((pc - d + 12) % 12)) return offset - d;
    if (intervals.includes((pc + d) % 12)) return offset + d;
  }
  return offset;
}

// MidiNoteDescriptor.link: 1 ties a step legato into the next one.
export const LINK_TIE = 1;
export function isTied(note: MidiNoteDescriptor | undefined): boolean {
  return (note?.link ?? 0) === LINK_TIE;
}

// MidiNoteDescriptor.ratchet: hits per step.
export const MAX_RATCHET = 4;
export function ratchetOf(note: MidiNoteDescriptor): number {
  return clamp(Math.round(note.ratchet ?? 1), 1, MAX_RATCHET);
}

// SequencerProcessor::Condition order: which passes a step plays on.
export const CONDITION_LABELS = ["Always", "1:2", "2:2", "1:4", "2:4", "3:4", "4:4", "First", "Not first"];
// Short forms for a 30px lane cell.
export const CONDITION_SHORT = ["", "1:2", "2:2", "1:4", "2:4", "3:4", "4:4", "1st", "!1st"];
export function conditionOf(note: MidiNoteDescriptor): number {
  return clamp(Math.round(note.condition ?? 0), 0, CONDITION_LABELS.length - 1);
}

// SequencerProcessor::defaultRateDivisionIndex — NOTE_DIVISIONS_BEATS' own
// index for DEFAULT_STEP_LENGTH_BEATS, and the Rate param's own reset value.
export const DEFAULT_RATE_DIVISION_INDEX = 1;

// A node's live Rate param value (a stepped index into NOTE_DIVISIONS_BEATS)
// -> the actual beats-per-step to use for every grid computation below.
// Falls back to the back-compat default for a project/param not yet loaded.
export function stepLengthBeatsForRateIndex(rateIndex: number | undefined): number {
  const index = rateIndex != null ? Math.round(rateIndex) : DEFAULT_RATE_DIVISION_INDEX;
  return NOTE_DIVISIONS_BEATS[index] ?? DEFAULT_STEP_LENGTH_BEATS;
}

// A Rate change rescales the WHOLE stored pattern by newStepBeats/
// oldStepBeats — see ProjectController::setSequencerRate's own comment for
// why this is the only lossless option (the same steps stay on/off and each
// step's Decay fraction is preserved; only the loop's total real-time
// duration changes). Exposed here purely for the optimistic store patch —
// the backend performs the authoritative rescale itself from its own
// current pattern, so this is a client-side prediction, not a second source
// of truth.
export function rescalePattern(
  notes: MidiNoteDescriptor[],
  patternLengthBeats: number,
  oldStepBeats: number,
  newStepBeats: number
): { notes: MidiNoteDescriptor[]; patternLengthBeats: number } {
  const ratio = newStepBeats / oldStepBeats;
  return {
    notes: notes.map((n) => ({ ...n, startBeat: n.startBeat * ratio, lengthBeats: n.lengthBeats * ratio })),
    patternLengthBeats: patternLengthBeats * ratio,
  };
}

// SequencerProcessor::numKeys's declaration order (0 = C .. 11 = B) — single
// source of truth for the Key select's option labels (SequencerNode.tsx
// renders its own bespoke label+select field rather than going through
// DeviceNode.tsx's shared ParamKnob/STEPPED_OPTION_LABELS path, so this
// array has no other copy to drift against).
export const KEY_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

// SequencerProcessor::minOctave/maxOctave.
export const MIN_OCTAVE = -4;
export const MAX_OCTAVE = 4;

// The classic octave number a shift of 0 lands on. FIXED_PITCH is 60, and
// pianoRollShared.tsx's pitchName names MIDI 60 "C3" (the common DAW
// convention — Cubase/Logic/Ableton/etc.). So the Octave param's signed
// shift `s` (what the backend actually stores, minOctave..maxOctave) shows
// to the user as octave number `s + SEQUENCER_BASE_OCTAVE`, matching the
// numbers a Piano Roll row displays. Backend units are unchanged — this is
// a label-only mapping.
export const SEQUENCER_BASE_OCTAVE = 3;

// A signed octave shift (the stored param value) -> the classic octave
// number shown in the Sequencer's Octave dropdown. Range -4..+4 displays as
// "-1".."7".
export function octaveLabel(octaveShift: number): string {
  return String(octaveShift + SEQUENCER_BASE_OCTAVE);
}

// Source/Nodes/SequencerProcessor.h's SequencerProcessor::fixedPitch (C3,
// the base pitch at the node's own Key param = C). A step's stored pitch is
// FIXED_PITCH + that step's own semitone offset (step pitch pass); the
// emitted pitch is fixedPitch + Key + Octave*12 + step offset + Pitch Mod.
export const FIXED_PITCH = 60;

// SequencerProcessor::minStepPitchOffset/maxStepPitchOffset.
export const MIN_STEP_PITCH = -36;
export const MAX_STEP_PITCH = 36;

export function stepPitchOffsetOf(note: MidiNoteDescriptor): number {
  return clamp(Math.round(note.pitch - FIXED_PITCH), MIN_STEP_PITCH, MAX_STEP_PITCH);
}

export function formatPitchOffset(offset: number): string {
  return offset > 0 ? `+${offset}` : String(offset);
}

export const DEFAULT_VELOCITY = 100 / 127; // normalized 0-1, MIDI velocity 100 - matches pianoRollShared.tsx's DEFAULT_VELOCITY_MIDI
export const DEFAULT_DECAY_FRACTION = 0.5; // gate length, as a fraction of one step

// A step's own Decay knob sweeps 0-200%, not 0-100% — a step can gate up to
// a full step into the next step's own span (a deliberate overlap, not a bug; see
// SequencerProcessor.cpp's stale-note-off suppression pass, which already
// generalizes to this case, and its own regression test
// runDecayOver100PercentOverlapTest in SequencerProcessorTests.cpp).
export const MAX_DECAY_FRACTION = 2.0;

// The Velocity/Decay knobs display in the units a user actually thinks in
// (MIDI velocity 0-127, Decay as a percentage) rather than this data
// model's own normalized units (velocity 0-1, decay as a bare fraction) —
// these convert between the two. Decay's percent is intentionally NOT
// clamped on the way in (percentToDecayFraction) beyond MAX_DECAY_FRACTION;
// the knob widget itself already enforces the 0-200 range, so this is only
// a safety net against a stray out-of-range call.
export const MIDI_VELOCITY_MAX = 127;
export const DECAY_PERCENT_MAX = 200;

export function velocityToMidi(velocity: number): number {
  return Math.round(clamp(velocity, 0, 1) * MIDI_VELOCITY_MAX);
}

export function midiToVelocity(midiVelocity: number): number {
  return clamp(midiVelocity / MIDI_VELOCITY_MAX, 0, 1);
}

export function decayFractionToPercent(decayFraction: number): number {
  return Math.round(decayFraction * 100);
}

export function percentToDecayFraction(percent: number): number {
  return clamp(percent / 100, 0, MAX_DECAY_FRACTION);
}

// A step's own play probability, MidiNoteDescriptor.chance (0..1, absent
// means 1). The knob shows it as 0-100%. SequencerProcessor's Chance DESIGN
// NOTE covers the seeded roll.
export const DEFAULT_CHANCE = 1;
export const CHANCE_PERCENT_MAX = 100;

export function chanceOf(note: MidiNoteDescriptor): number {
  return clamp(note.chance ?? DEFAULT_CHANCE, 0, 1);
}

export function chanceToPercent(chance: number): number {
  return Math.round(clamp(chance, 0, 1) * CHANCE_PERCENT_MAX);
}

export function percentToChance(percent: number): number {
  return clamp(percent / CHANCE_PERCENT_MAX, 0, 1);
}

export function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

export function numStepsFromPatternLength(patternLengthBeats: number, stepLengthBeats: number): number {
  return clamp(Math.round(patternLengthBeats / stepLengthBeats), MIN_STEPS, MAX_STEPS);
}

export function patternLengthFromNumSteps(numSteps: number, stepLengthBeats: number): number {
  return numSteps * stepLengthBeats;
}

// Step identity is its startBeat (there's no id field in this data model,
// same precedent MidiNoteDescriptor already sets for Piano Roll notes — see
// pianoRollShared.tsx's sameNote). Pitch isn't part of the comparison: a
// step's pitch is a per-step value, not part of its identity.
export function findStep(notes: MidiNoteDescriptor[], stepIndex: number, stepLengthBeats: number): MidiNoteDescriptor | undefined {
  const startBeat = stepIndex * stepLengthBeats;
  return notes.find((n) => Math.abs(n.startBeat - startBeat) < 1e-6);
}

// A step's own Decay, expressed as a fraction (0, MAX_DECAY_FRACTION] of one
// step's length — the inverse of how SequencerNode.tsx's own setStepDecay
// turns a fraction back into `lengthBeats` when writing a step.
export function decayFractionOf(note: MidiNoteDescriptor, stepLengthBeats: number): number {
  return clamp(note.lengthBeats / stepLengthBeats, 0, MAX_DECAY_FRACTION);
}
