/**
 * Granular ids and labels, in GranularProcessor.h enum order.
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

// Live ring length, what Position spans in Live.
export const LIVE_BUFFER_SECONDS = 8;
