/**
 * Pitch Tracker ids and range, matching PitchTrackerProcessor.h.
 */
import { pitchName } from "@/nodes/pianoRollShared";

export const RANGE_LOW_PARAM_ID = 1;
export const RANGE_HIGH_PARAM_ID = 2;
export const THRESHOLD_PARAM_ID = 3;
export const CONFIDENCE_PARAM_ID = 4;
export const MIN_LENGTH_PARAM_ID = 5;

export const MIN_NOTE = 24;
export const MAX_NOTE = 96;

export const RANGE_LABELS: readonly string[] = Array.from({ length: MAX_NOTE - MIN_NOTE + 1 }, (_, i) =>
  pitchName(MIN_NOTE + i),
);
