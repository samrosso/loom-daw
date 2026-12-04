/**
 * Pitch Tracker param ids and note range. Ids and limits match Source/Nodes/
 * PitchTrackerProcessor.h. Range Low/High are stepped MIDI note numbers, so
 * RANGE_LABELS names each one from MIN_NOTE up, the same contract
 * DeviceNode.tsx's STEPPED_OPTION_LABELS keeps for other stepped params.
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
