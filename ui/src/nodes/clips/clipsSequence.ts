/**
 * Pure Sequence-mode helpers for the MIDI/Audio Clips nodes
 * (ClipsNodeBody.tsx). A hand mirror of Source/Nodes/SwitchSequence.h and
 * GraphTypes.h's snapSequenceStepBeats (no shared schema, AGENTS.md gotcha
 * 8): the step list is anchored at bar 1 (ppq 0) and loops, so the step in
 * effect is a pure function of the song position. That makes the UI's step
 * highlight, playhead and countdown exact, read straight from ppqPosition.
 */
import type { MidiSwitchRotationStep } from "@/types";
import { SIXTEENTH_BEATS, SIXTEENTHS_PER_BAR, SIXTEENTHS_PER_BEAT } from "@/lib/length/lengthUnits";

export const MIN_STEP_BEATS = SIXTEENTH_BEATS;
const MAX_STEP_BEATS = 1024;

export function snapStepBeats(beats: number): number {
  if (!(beats > 0)) return MIN_STEP_BEATS;
  const snapped = Math.round(beats / MIN_STEP_BEATS) * MIN_STEP_BEATS;
  return Math.min(MAX_STEP_BEATS, Math.max(MIN_STEP_BEATS, snapped));
}

export interface SequenceCursor {
  index: number;
  inputPort: number;
  start: number;
  end: number;
}

// The steps the backend actually plays: the authored list, or, while it is
// empty, every declared input for one Quantize length each.
export function playedSteps(
  rotation: MidiSwitchRotationStep[],
  inputPorts: number[],
  quantizeBeats: number,
): MidiSwitchRotationStep[] {
  if (rotation.length > 0) return rotation;
  return inputPorts.map((inputPort) => ({ inputPort, lengthBeats: quantizeBeats }));
}

export function totalBeats(steps: MidiSwitchRotationStep[]): number {
  return steps.reduce((sum, s) => sum + s.lengthBeats, 0);
}

export function sequenceAt(steps: MidiSwitchRotationStep[], ppq: number): SequenceCursor | null {
  const total = totalBeats(steps);
  if (steps.length === 0 || !(total > 0)) return null;
  const loopStart = Math.floor(ppq / total) * total;
  let start = loopStart;
  for (let i = 0; i < steps.length; i++) {
    const end = start + steps[i].lengthBeats;
    if (ppq < end || i === steps.length - 1) return { index: i, inputPort: steps[i].inputPort, start, end };
    start = end;
  }
  return null;
}

// "bars.beat.16th" as LengthField shows it, e.g. 6 beats -> "1.2.0".
export function formatBbs(beats: number): string {
  const ticks = Math.round(beats / SIXTEENTH_BEATS);
  const bars = Math.floor(ticks / SIXTEENTHS_PER_BAR);
  const rest = ticks - bars * SIXTEENTHS_PER_BAR;
  return `${bars}.${Math.floor(rest / SIXTEENTHS_PER_BEAT)}.${rest % SIXTEENTHS_PER_BEAT}`;
}
