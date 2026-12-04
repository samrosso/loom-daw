/**
 * Arpeggiator param ids and option labels. Ids match Source/Nodes/
 * ArpeggiatorProcessor.h; every label list follows that header's enum or
 * table order exactly (Mode, the Rate table, Feel), the same contract
 * DeviceNode.tsx's STEPPED_OPTION_LABELS keeps for other stepped params.
 */
export const MODE_PARAM_ID = 1;
export const RATE_PARAM_ID = 2;
export const FEEL_PARAM_ID = 3;
export const OCTAVES_PARAM_ID = 4;
export const GATE_PARAM_ID = 5;
export const SWING_PARAM_ID = 6;
export const LATCH_PARAM_ID = 7;

export const MODE_LABELS = ["Up", "Down", "Up/Down", "Down/Up", "Random", "As Played", "Chord"] as const;
// Chip text, where the full label would not fit a quarter-width chip.
export const MODE_SHORT_LABELS = ["Up", "Down", "Up/Dn", "Dn/Up", "Rand", "Played", "Chord"] as const;
export const CHORD_MODE_INDEX = 6;

export const RATE_LABELS = ["1/1", "1/2", "1/4", "1/8", "1/16", "1/32"] as const;
export const FEEL_LABELS = ["Straight", "Dotted", "Triplet"] as const;
export const OCTAVE_LABELS = ["1", "2", "3", "4"] as const;
export const MIN_OCTAVES = 1;

// ArpeggiatorProcessor::displayChord: every held note sounds this step.
export const DISPLAY_CHORD = -2;
