/**
 * Pure helpers for SequencerNode.
 */
import type { MidiNoteDescriptor } from "@/types";
import { NOTE_DIVISIONS_BEATS } from "@/lib/length/lengthUnits";
import { CUSTOM_SCALE_INDEX, SCALE_INTERVALS, SCALE_LABELS as SCALE_FIT_SCALE_LABELS } from "@/nodes/scaleFitShared";

// Back-compat default step, a sixteenth.
// Matches defaultRateDivisionIndex, so old projects sound identical.
export const DEFAULT_STEP_LENGTH_BEATS = 0.25;

export const DEFAULT_STEP_COUNT = 16;
export const MIN_STEPS = 1;
export const MAX_STEPS = 64;

// SequencerProcessor.h node param ids.
export const KEY_PARAM_ID = 1;
export const OCTAVE_PARAM_ID = 2;
export const VELOCITY_MOD_PARAM_ID = 3;
export const DECAY_MOD_PARAM_ID = 4;
export const RATE_PARAM_ID = 5;
export const ONE_SHOT_PARAM_ID = 6;
export const PITCH_MOD_PARAM_ID = 7;
export const CHANCE_MOD_PARAM_ID = 8;
export const SEED_PARAM_ID = 9;
// See the groove DESIGN NOTE in SequencerProcessor.h.
export const SWING_PARAM_ID = 10;
export const DIRECTION_PARAM_ID = 11;
export const SCALE_PARAM_ID = 12;

// SequencerProcessor::Direction order.
export const DIRECTION_LABELS = ["Forward", "Reverse", "Ping-Pong", "Random"];
export const DIRECTION_FORWARD = 0;
export const DIRECTION_RANDOM = 3;

// Off, then ScaleFit scales except Custom.
export const SCALE_CHOICES: (number | null)[] = [null, ...SCALE_INTERVALS.map((_, i) => i).filter((i) => i !== CUSTOM_SCALE_INDEX)];
export const SCALE_CHOICE_LABELS = SCALE_CHOICES.map((i) => (i === null ? "Off" : SCALE_FIT_SCALE_LABELS[i]));

// Intervals relative to root, null for Off.
export function scaleIntervalsForChoice(choice: number | undefined): number[] | null {
  const index = SCALE_CHOICES[Math.round(choice ?? 0)];
  return index == null ? null : SCALE_INTERVALS[index];
}

// Like fitPitch with Snap Nearest; ties go lower.
export function snapOffset(offset: number, intervals: number[] | null): number {
  if (!intervals || intervals.length === 0) return offset;
  const pc = ((offset % 12) + 12) % 12;
  for (let d = 0; d <= 6; d++) {
    if (intervals.includes((pc - d + 12) % 12)) return offset - d;
    if (intervals.includes((pc + d) % 12)) return offset + d;
  }
  return offset;
}

// Offset as played. Pitch Mod moves the snap point.
// Snapping is relative to Key, so step space math holds.
export function playedStepOffset(offset: number, pitchMod: number, intervals: number[] | null): number {
  if (!intervals) return offset;
  const m = clamp(Math.round(pitchMod), MIN_STEP_PITCH, MAX_STEP_PITCH);
  return snapOffset(offset + m, intervals) - m;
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

// SequencerProcessor::Condition order.
export const CONDITION_LABELS = ["Always", "1:2", "2:2", "1:4", "2:4", "3:4", "4:4", "First", "Not first"];
// Short forms for a 30px lane cell.
export const CONDITION_SHORT = ["", "1:2", "2:2", "1:4", "2:4", "3:4", "4:4", "1st", "!1st"];
export function conditionOf(note: MidiNoteDescriptor): number {
  return clamp(Math.round(note.condition ?? 0), 0, CONDITION_LABELS.length - 1);
}

// SequencerProcessor::defaultRateDivisionIndex.
export const DEFAULT_RATE_DIVISION_INDEX = 1;

// Rate index to beats per step, with fallback.
export function stepLengthBeatsForRateIndex(rateIndex: number | undefined): number {
  const index = rateIndex != null ? Math.round(rateIndex) : DEFAULT_RATE_DIVISION_INDEX;
  return NOTE_DIVISIONS_BEATS[index] ?? DEFAULT_STEP_LENGTH_BEATS;
}

// Optimistic prediction of ProjectController::setSequencerRate.
// The backend rescales authoritatively.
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

// SequencerProcessor::numKeys order, 0 is C.
export const KEY_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

// SequencerProcessor::minOctave/maxOctave.
export const MIN_OCTAVE = -4;
export const MAX_OCTAVE = 4;

// Shift 0 shows as octave 3. Label only.
export const SEQUENCER_BASE_OCTAVE = 3;

// Signed shift to displayed octave number.
export function octaveLabel(octaveShift: number): string {
  return String(octaveShift + SEQUENCER_BASE_OCTAVE);
}

// SequencerProcessor::fixedPitch. Emitted pitch adds
// Key, Octave*12, step offset and Pitch Mod.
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

export const DEFAULT_VELOCITY = 100 / 127; // MIDI 100, as DEFAULT_VELOCITY_MIDI.
export const DEFAULT_DECAY_FRACTION = 0.5; // gate length, as a fraction of one step.

// Decay reaches 200%, overlapping the next step deliberately.
// SequencerProcessor's note-off suppression handles it.
export const MAX_DECAY_FRACTION = 2.0;

// Display units to model units and back.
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

// MidiNoteDescriptor.chance; absent means 1.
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

// Identity is startBeat; pitch is a per-step value.
export function findStep(notes: MidiNoteDescriptor[], stepIndex: number, stepLengthBeats: number): MidiNoteDescriptor | undefined {
  const startBeat = stepIndex * stepLengthBeats;
  return notes.find((n) => Math.abs(n.startBeat - startBeat) < 1e-6);
}

// Decay as a step fraction, inverse of setStepDecay.
export function decayFractionOf(note: MidiNoteDescriptor, stepLengthBeats: number): number {
  return clamp(note.lengthBeats / stepLengthBeats, 0, MAX_DECAY_FRACTION);
}
