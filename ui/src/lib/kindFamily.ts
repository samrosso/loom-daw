/**
 * Which cable color stands for a node kind: the palette row stripe and
 * glyph (Palette.tsx) and the node header stripe on the canvas (store.ts's
 * toFlowNode) both read it, so a node looks the same in both places.
 *
 * The color is the exact PORT_COLORS hue (lib/portColors.ts) of the port
 * that defines the node's role, checked against each kind's real ports in
 * ProjectController::buildDescriptor:
 *  - A node carrying two signal types takes its defining one. Sampler,
 *    Oscillator and AudioLoop take their Audio Out. Lfo, Envelope and
 *    CurveLfo take their Control Mod Out over the MIDI Retrigger In.
 *    AudioSwitch and Resampler take their audio over the MIDI Trigger In.
 *    ButtonMacro takes its Control Out over its Midi Out.
 *  - MidiRecorder is MIDI In/Out only, so MIDI, unlike Recorder.
 *  - Neutral means no cable color to promise. Note has no ports ever.
 *    Group starts with none until the user adds some. An empty Plugin slot
 *    has none until a plugin loads; a loaded one is resolved from its real
 *    ports by kindFamilyOf below.
 */
import type { NodeKind, PortDescriptor } from "@/types";

export type KindFamily = "audio" | "midi" | "control" | "neutral";

export const KIND_FAMILY: Record<NodeKind, KindFamily> = {
  gain: "audio",
  pan: "audio",
  mixer: "audio",
  input: "audio",
  output: "audio",
  plugin: "neutral",
  pianoroll: "midi",
  sequencer: "midi",
  pianoInput: "midi",
  midiOutput: "midi",
  hardwareInput: "audio",
  sampler: "audio",
  drumKit: "audio",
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
  // Audio in, but what it makes is modulation.
  envelopeFollower: "control",
  // MIDI in, but what it makes is modulation.
  midiToControl: "control",
  looper: "audio",
  midiSwitch: "midi",
  audioSwitch: "audio",
  modSwitch: "control",
  noiseModulator: "control",
  scaleFit: "midi",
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
  // Audio in, but what it makes is MIDI.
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
  // The palette row has no fixed kind; on the canvas kindFamilyOf reads
  // the tunnel's port instead.
  tunnelIn: "neutral",
  tunnelOut: "neutral",
  group: "neutral",
  groupInput: "neutral",
  groupOutput: "neutral",
  unknown: "neutral",
};

// The row class Palette.tsx's blocks and FileBrowser.tsx's rows color from.
export function kindFamilyClass(kind: NodeKind): string {
  return `palette--${KIND_FAMILY[kind] ?? "neutral"}`;
}

// A loaded plugin: an audio output makes it audio (effect or instrument),
// else a MIDI output makes it a MIDI generator. Every other kind is fixed.
export function kindFamilyOf(kind: NodeKind, ports: readonly PortDescriptor[] = []): KindFamily {
  // A tunnel's one port carries its channel's signal kind.
  if (kind === "tunnelIn" || kind === "tunnelOut") return ports[0]?.kind ?? "neutral";
  if (kind !== "plugin") return KIND_FAMILY[kind] ?? "neutral";
  if (ports.some((p) => p.direction === "out" && p.kind === "audio")) return "audio";
  if (ports.some((p) => p.direction === "out" && p.kind === "midi")) return "midi";
  return "neutral";
}
