/**
 * Cable color per node kind, for palette and header stripes.
 * Uses the PORT_COLORS hue of the defining port.
 * Check changes against ProjectController::buildDescriptor.
 * Neutral means no cable color to promise.
 */
import type { NodeKind, PortDescriptor } from "@/types";

export type KindFamily = "audio" | "midi" | "control" | "neutral";

export const KIND_FAMILY: Record<NodeKind, KindFamily> = {
  gain: "audio",
  pan: "audio",
  mixer: "audio",
  input: "audio",
  output: "audio",
  feedbackDelay: "audio",
  plugin: "audio",
  pianoroll: "midi",
  sequencer: "midi",
  pianoInput: "midi",
  midiOutput: "midi",
  hardwareInput: "audio",
  sampler: "audio",
  drumKit: "audio",
  drumSynth: "audio",
  drumPattern: "midi",
  oscillator: "audio",
  filter: "audio",
  parametricEq: "audio",
  compressor: "audio",
  saturation: "audio",
  chorus: "audio",
  phaser: "audio",
  flanger: "audio",
  pitchShifter: "audio",
  reverb: "audio",
  stereoutility: "audio",
  meter: "audio",
  lfo: "control",
  envelope: "control",
  curveLfo: "control",
  // Output is modulation.
  envelopeFollower: "control",
  // Output is modulation.
  midiToControl: "control",
  looper: "audio",
  midiSwitch: "midi",
  audioSwitch: "audio",
  modSwitch: "control",
  noiseModulator: "control",
  scaleFit: "midi",
  chord: "midi",
  arpeggiator: "midi",
  midiTranspose: "midi",
  midiVelocity: "midi",
  midiSplitter: "midi",
  midiClock: "midi",
  delay: "audio",
  macro: "control",
  math: "control",
  granular: "audio",
  limiter: "audio",
  gate: "audio",
  vocoder: "audio",
  // Output is MIDI.
  pitchTracker: "midi",
  buttonMacro: "control",
  bandsplitter: "audio",
  stereosplitter: "audio",
  stereomerger: "audio",
  fade: "audio",
  recorder: "audio",
  midiRecorder: "midi",
  resampler: "audio",
  audioLoop: "audio",
  note: "neutral",
  // kindFamilyOf reads the tunnel's port instead.
  tunnelIn: "neutral",
  tunnelOut: "neutral",
  group: "neutral",
  groupInput: "neutral",
  groupOutput: "neutral",
  unknown: "neutral",
};

// Row class for Palette.tsx and FileBrowser.tsx.
export function kindFamilyClass(kind: NodeKind): string {
  return `palette--${KIND_FAMILY[kind] ?? "neutral"}`;
}

// Plugins: audio out wins, else MIDI out.
// Empty or portless plugins take the table's value.
export function kindFamilyOf(kind: NodeKind, ports: readonly PortDescriptor[] = []): KindFamily {
  // A tunnel's one port sets its kind.
  if (kind === "tunnelIn" || kind === "tunnelOut") return ports[0]?.kind ?? "neutral";
  if (kind !== "plugin") return KIND_FAMILY[kind] ?? "neutral";
  if (ports.some((p) => p.direction === "out" && p.kind === "audio")) return "audio";
  if (ports.some((p) => p.direction === "out" && p.kind === "midi")) return "midi";
  return KIND_FAMILY.plugin;
}
