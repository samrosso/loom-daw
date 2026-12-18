/**
 * Value format per NodeKind and param name.
 * Unlisted params fall back to "number".
 * ParamKnob's `format` prop overrides.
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
  // dB shown as -inf at a silent floor.
  | "dbSilentAtMin"
  | "hz"
  | "ms"
  // Stored in seconds.
  | "seconds"
  | "semitones"
  | "cents"
  // Stored fraction, shown as percent.
  | "percent"
  // Stored in percent units.
  | "percentValue"
  // Cycle fraction, shown as degrees.
  | "degrees"
  | "pan"
  | "ratio"
  // Shown as note name, typed as number.
  | "note"
  // Bottom of range means Any.
  | "noteAnyAtMin"
  // Top of range means Off.
  | "msOffAtMax"
  // Multiple of another value.
  | "multiplier"
  | "beats";

const ADSR_MS = { Attack: "ms", Decay: "ms", Release: "ms", Sustain: "percent" } as const;

const PARAM_FORMATS: Record<string, Record<string, ParamFormat>> = {
  gain: { Gain: "dbSilentAtMin" },
  pan: { Pan: "pan" },
  fade: { Balance: "percent" },
  sampler: {
    "Output Gain": "dbSilentAtMin",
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
    Glide: "ms",
    "Key Low": "note",
    "Key High": "note",
  },
  granular: {
    "Output Gain": "dbSilentAtMin",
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
    "Output Gain": "dbSilentAtMin",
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
  stereoutility: { Width: "percent", Gain: "db" },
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
  resampler: { "Input Gain": "db", "Output Gain": "db", "Start Offset": "ms" },
  looper: { "Output Gain": "db", Feedback: "percent" },
  audioSwitch: { Fade: "ms" },
  modSwitch: { Glide: "ms" },
  midiTranspose: { Semitones: "semitones" },
  midiVelocity: { Scale: "percent" },
  // MidiSplitterNode.tsx uses these short names.
  midiSplitter: { Key: "note" },
  midiClock: { Rate: "ms", Gate: "percent", Pitch: "note" },
  midiOutput: { Offset: "ms" },
  arpeggiator: { Gate: "percent", Swing: "percent" },
  chord: { Center: "note", Offset: "semitones", Strum: "ms", Tilt: "percentValue", Humanize: "percentValue" },
  pitchTracker: { Threshold: "db", Confidence: "percent", "Min Length": "ms" },
  sequencer: { Swing: "percent", "Velocity Mod": "percent", "Decay Mod": "percent", "Pitch Mod": "semitones", "Chance Mod": "percent" },
  drumPattern: { Swing: "percent" },
  // Names repeat across Types with one meaning each.
  drumSynth: {
    "Output Gain": "dbSilentAtMin",
    Pan: "pan",
    Velocity: "percent",
    Root: "note",
    "Choke Note": "noteAnyAtMin",
    "Key Track": "percent",
    Tune: "semitones",
    "Bend Range": "semitones",
    Pitch: "hz",
    Sweep: "semitones",
    "Sweep Time": "ms",
    Decay: "ms",
    Hold: "ms",
    Click: "percent",
    Tone: "hz",
    Drive: "percent",
    "Tone Decay": "ms",
    Modes: "percent",
    Bend: "semitones",
    Snappy: "percent",
    "Noise Decay": "ms",
    "Noise Tone": "hz",
    Resonance: "percent",
    Spacing: "ms",
    Tail: "ms",
    Ratio: "multiplier",
    Color: "hz",
    Noise: "percent",
    Spread: "percent",
    "Body Decay": "ms",
    Shimmer: "ms",
    Balance: "percent",
    "Bend Time": "ms",
    Skin: "percent",
    "Skin Tone": "hz",
    Snap: "percent",
  },
};

// Drum Kit params are "<pad> <param>": use the last word.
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
  // Mixer channels "Level N" grow at runtime.
  if (kind === "mixer" && (name.startsWith("Level") || name === "Output Level")) return "db";
  if (kind === "drumKit") return DRUM_PAD_FORMATS[name.split(" ").pop() ?? ""] ?? "number";
  // Backend "Band N Freq", or ParametricEqNode.tsx's short "Freq".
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
    case "noteAnyAtMin":
      return value <= rangeStart + 0.5 ? "Any" : formatPitch(value);
    case "msOffAtMax":
      return rangeEnd !== undefined && value >= rangeEnd - 0.5 ? "Off" : formatMs(value);
    case "multiplier":
      return `×${(Math.round(value * 100) / 100).toFixed(2)}`;
    case "beats":
      return `${Math.round(value * 100) / 100} ${value === 1 ? "beat" : "beats"}`;
    case "number":
      return formatNumber(value);
  }
}

// Percent and degrees are typed as displayed, not stored.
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
