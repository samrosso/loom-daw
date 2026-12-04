/**
 * Granular param ids and option labels. Ids match Source/Nodes/
 * GranularProcessor.h; every label list follows that header's enum order
 * exactly (Source, Window), the same contract DeviceNode.tsx's
 * STEPPED_OPTION_LABELS keeps for other stepped params.
 */
export const GAIN_PARAM_ID = 1;
export const SOURCE_PARAM_ID = 2;
export const POSITION_PARAM_ID = 3;
export const SPRAY_PARAM_ID = 4;
export const GRAIN_SIZE_PARAM_ID = 5;
export const DENSITY_PARAM_ID = 6;
export const PITCH_PARAM_ID = 7;
export const PITCH_SPREAD_PARAM_ID = 8;
export const PAN_SPREAD_PARAM_ID = 9;
export const REVERSE_PARAM_ID = 10;
export const WINDOW_PARAM_ID = 11;
export const ATTACK_PARAM_ID = 12;
export const DECAY_PARAM_ID = 13;
export const SUSTAIN_PARAM_ID = 14;
export const RELEASE_PARAM_ID = 15;
export const DRONE_PARAM_ID = 16;

export const SOURCE_LABELS = ["Sample", "Live"] as const;
export const LIVE_SOURCE_INDEX = 1;
export const WINDOW_LABELS = ["Hann", "Triangle", "Tukey", "Perc"] as const;

// GranularProcessor::liveBufferSeconds: the Live ring's length, the span
// Position covers in Live mode.
export const LIVE_BUFFER_SECONDS = 8;
