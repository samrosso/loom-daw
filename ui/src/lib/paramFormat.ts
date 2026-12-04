/**
 * Which kind of value each native param holds, so ParamKnob (and anything
 * else showing a param) reads and edits it through one formatter per kind
 * (lib/format.ts) instead of a bare two-decimal number.
 *
 * Keyed by NodeKind then param name, same shape as DeviceNode.tsx's
 * STEPPED_OPTION_LABELS. A param not listed here (a plugin param, most
 * commonly) falls back to "number". A call site can still force a format
 * with ParamKnob's own `format` prop, e.g. when it renames the param.
 */
import {
  formatCents,
  formatDb,
  formatDegrees,
  formatHz,
  formatMs,
  formatNumber,
  formatPan,
  formatPercent,
  formatPercentValue,
  formatPitch,
  formatRatio,
  formatSeconds,
  formatSemitones,
} from "@/lib/format";

export type ParamFormat =
  | "number"
  | "db"
  // dB whose range floor is true silence, shown as -inf there
  // (ModulatableParam.h's DecibelRange::silentAtMin).
  | "dbSilentAtMin"
  | "hz"
  | "ms"
  // Stored in seconds (Reverb's Decay).
  | "seconds"
  | "semitones"
  | "cents"
  // 0..1 (or -1..1) stored fraction, shown and typed as a percent.
  | "percent"
  // Already stored in percent units (Delay's 0..95 Feedback).
  | "percentValue"
  // 0..1 cycle fraction, shown and typed in degrees.
  | "degrees"
  | "pan"
  | "ratio"
  // MIDI note number shown as a note name ("C3" is 60), typed as the number.
  | "note"
  // Milliseconds whose range top means Off (a Drum Kit pad's Decay).
  | "msOffAtMax"
  // A multiple of another value (Reverb's Bass Decay, x0.5..x2).
  | "multiplier";

const ADSR_MS = { Attack: "ms", Decay: "ms", Release: "ms", Sustain: "percent" } as const;

const PARAM_FORMATS: Record<string, Record<string, ParamFormat>> = {
  gain: { Gain: "dbSilentAtMin" },
  pan: { Pan: "pan" },
  fade: { Balance: "percent" },
  sampler: {
    Gain: "dbSilentAtMin",
    Pan: "pan",
    ...ADSR_MS,
    Tune: "semitones",
    Start: "percent",
    End: "percent",
    "Fade Time": "ms",
    Root: "note",
    Velocity: "percent",
    "Bend Range": "semitones",
    "Loop Start": "percent",
    "Loop End": "percent",
  },
  granular: {
    Gain: "dbSilentAtMin",
    ...ADSR_MS,
    Position: "percent",
    Spray: "ms",
    "Grain Size": "ms",
    Pitch: "semitones",
    "Pitch Spread": "semitones",
    "Pan Spread": "percent",
    Reverse: "percent",
  },
  oscillator: {
    Gain: "dbSilentAtMin",
    "Coarse Tune": "semitones",
    "Fine Tune": "cents",
    "Pulse Width": "percent",
    "Unison Detune": "cents",
    ...ADSR_MS,
    Pan: "pan",
    Phase: "degrees",
    Glide: "ms",
    Velocity: "percent",
    "Bend Range": "semitones",
    Spread: "percent",
    Blend: "percent",
    Drift: "percent",
    "B Coarse": "semitones",
    "B Fine": "cents",
    "A/B Mix": "percent",
    Ring: "percent",
    "Sub Level": "dbSilentAtMin",
  },
  filter: { Cutoff: "hz", Gain: "db" },
  compressor: { Threshold: "db", Ratio: "ratio", Attack: "ms", Release: "ms", "Makeup Gain": "db" },
  limiter: { "Input Gain": "db", Ceiling: "db", Release: "ms" },
  gate: {
    Threshold: "db",
    Range: "db",
    Ratio: "ratio",
    Attack: "ms",
    Hold: "ms",
    Release: "ms",
    Hysteresis: "db",
  },
  vocoder: {
    Pitch: "note",
    "Low Freq": "hz",
    "High Freq": "hz",
    Width: "percent",
    Formant: "semitones",
    Attack: "ms",
    Release: "ms",
    Sibilance: "percent",
    Mix: "percent",
    "Output Gain": "db",
  },
  saturation: {
    Morph: "percent",
    Drive: "db",
    "Shape A": "percent",
    "Shape B": "percent",
    Bias: "percent",
    "Input Gain": "db",
    "Output Gain": "db",
    Mix: "percent",
    Tone: "hz",
    Emphasis: "db",
    "Emphasis Freq": "hz",
    "Low Keep": "hz",
    Spread: "percent",
    Dynamics: "percent",
    Response: "ms",
    Sag: "percent",
    Gate: "db",
    Feedback: "percent",
    "Feedback Tone": "hz",
    "Crush Rate": "hz",
  },
  chorus: { Rate: "hz", Depth: "percent", Delay: "ms", Feedback: "percent", Stereo: "degrees", Mix: "percent" },
  phaser: { Rate: "hz", Depth: "percent", Freq: "hz", Feedback: "percent", Stereo: "degrees", Mix: "percent" },
  flanger: { Rate: "hz", Depth: "percent", Delay: "ms", Feedback: "percent", Stereo: "degrees", Mix: "percent" },
  pitchShifter: { Semitones: "semitones", Fine: "cents", Window: "ms", Feedback: "percent", Mix: "percent" },
  reverb: {
    "Room Size": "percent",
    Damping: "percent",
    Mix: "percent",
    Width: "percent",
    "Pre-Delay": "ms",
    Decay: "seconds",
    "Low Cut Freq": "hz",
    "High Cut Freq": "hz",
    Modulation: "percent",
    Early: "percent",
    "Bass Decay": "multiplier",
    Crossover: "hz",
    Diffusion: "percent",
    Duck: "db",
    "Duck Release": "ms",
    Shimmer: "percent",
  },
  stereoutility: { Width: "percent", "Trim Gain": "db" },
  lfo: { Rate: "hz", Phase: "degrees", Amount: "percent", Offset: "percent" },
  curveLfo: { Rate: "hz", Phase: "degrees", Delay: "ms", Rise: "ms", Amount: "percent", Offset: "percent", Slew: "ms" },
  noiseModulator: {
    Rate: "hz",
    Smooth: "percent",
    Chance: "percent",
    Bias: "percent",
    Amount: "percent",
    Offset: "percent",
    Jitter: "percent",
    Spread: "percent",
    "Rise/Fall": "percent",
    Mutate: "percent",
    Rough: "percent",
    "Corr B": "percent",
    "Gate Len": "percent",
    Root: "note",
    Range: "semitones",
  },
  envelope: { ...ADSR_MS },
  envelopeFollower: { Gain: "db", Attack: "ms", Release: "ms", Floor: "db" },
  midiToControl: { "Low Note": "note", "High Note": "note", Smooth: "ms" },
  delay: {
    "L Time": "ms",
    "R Time": "ms",
    "L Offset": "ms",
    "R Offset": "ms",
    Feedback: "percentValue",
    "Filter Freq": "hz",
    Mix: "percent",
  },
  bandsplitter: {
    "Low/Mid Freq": "hz",
    "Mid/High Freq": "hz",
    "Low Gain": "db",
    "Mid Gain": "db",
    "High Gain": "db",
  },
  recorder: { "Input Gain": "db" },
  hardwareInput: { Gain: "db" },
  resampler: { "Input Gain": "db", "Play Gain": "db", "Start Offset": "ms" },
  looper: { Level: "db", Feedback: "percent" },
  audioSwitch: { Fade: "ms" },
  modSwitch: { Glide: "ms" },
  midiTranspose: { Semitones: "semitones" },
  midiVelocity: { Scale: "percent" },
  // MidiSplitterNode.tsx passes each output's params under these short names.
  midiSplitter: { Key: "note" },
  midiClock: { Rate: "ms", Gate: "percent", Pitch: "note" },
  midiOutput: { Offset: "ms" },
  arpeggiator: { Gate: "percent", Swing: "percent" },
  pitchTracker: { Threshold: "db", Confidence: "percent", "Min Length": "ms" },
  sequencer: { "Velocity Mod": "percent", "Decay Mod": "percent", "Pitch Mod": "semitones", "Chance Mod": "percent" },
  drumPattern: { Swing: "percent" },
};

// A Drum Kit's params are named "<pad name> <param>" (DrumKitTraits.cpp),
// so the format comes from the last word.
const DRUM_PAD_FORMATS: Record<string, ParamFormat> = {
  Gain: "dbSilentAtMin",
  Pan: "pan",
  Tune: "semitones",
  Start: "percent",
  End: "percent",
  Attack: "ms",
  Decay: "msOffAtMax",
  Release: "ms",
  Velocity: "percent",
};

export function paramFormatFor(kind: string | undefined, name: string): ParamFormat {
  if (!kind) return "number";
  // Mixer channels are named "Level 1", "Level 2"... and grow at runtime.
  if (kind === "mixer" && name.startsWith("Level")) return "db";
  if (kind === "drumKit") return DRUM_PAD_FORMATS[name.split(" ").pop() ?? ""] ?? "number";
  // Parametric EQ bands are "Band N Freq"/"Band N Gain" on the backend, or
  // the short "Freq"/"Gain" ParametricEqNode.tsx shows.
  if (kind === "parametricEq") {
    if (name.endsWith("Freq")) return "hz";
    if (name.endsWith("Gain")) return "db";
  }
  return PARAM_FORMATS[kind]?.[name] ?? "number";
}

export function formatParamValue(format: ParamFormat, value: number, rangeStart: number, rangeEnd?: number): string {
  const bipolar = rangeStart < 0;
  switch (format) {
    case "db":
      return formatDb(value);
    case "dbSilentAtMin":
      return formatDb(value, { silent: value <= rangeStart });
    case "hz":
      return formatHz(value);
    case "ms":
      return formatMs(value);
    case "seconds":
      return formatSeconds(value);
    case "semitones":
      return formatSemitones(value);
    case "cents":
      return formatCents(value);
    case "percent":
      return formatPercent(value, bipolar);
    case "percentValue":
      return formatPercentValue(value, bipolar);
    case "degrees":
      return formatDegrees(value);
    case "pan":
      return formatPan(value);
    case "ratio":
      return formatRatio(value);
    case "note":
      return formatPitch(value);
    case "msOffAtMax":
      return rangeEnd !== undefined && value >= rangeEnd - 0.5 ? "Off" : formatMs(value);
    case "multiplier":
      return `×${(Math.round(value * 100) / 100).toFixed(2)}`;
    case "number":
      return formatNumber(value);
  }
}

// How a typed value maps onto the stored one: a percent or degree is typed
// in its displayed units (35, not 0.35). Every other format types the
// stored number as is.
export interface ValueScale {
  toDisplay: (stored: number) => number;
  fromDisplay: (typed: number) => number;
}

const PERCENT_SCALE: ValueScale = { toDisplay: (v) => v * 100, fromDisplay: (n) => n / 100 };
const DEGREES_SCALE: ValueScale = { toDisplay: (v) => v * 360, fromDisplay: (n) => n / 360 };

export function paramEditScale(format: ParamFormat): ValueScale | undefined {
  if (format === "percent" || format === "pan") return PERCENT_SCALE;
  if (format === "degrees") return DEGREES_SCALE;
  return undefined;
}
