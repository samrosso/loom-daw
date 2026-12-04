/**
 * Pure data helpers for AudioSwitchNode — an audio source switcher
 * (Source/Nodes/AudioSwitchProcessor.h). midiSwitchShared.ts's exact
 * analogue, ports/state swapped from MIDI to audio — see that file's own
 * doc comment for the split-out-file rationale.
 */
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, PortDescriptor } from "@/types";
import { DEFAULT_WEIGHT } from "@/nodes/midiSwitchShared";

// Source/Nodes/AudioSwitchProcessor.h's maxInputs/minInputs.
export const MAX_INPUTS = 8;
export const MIN_INPUTS = 1;

// The Stop/Resume picks and the Mode values, shared with the MIDI Clips node.
export {
  SWITCH_STOP_PORT_ID,
  SWITCH_RESUME_PORT_ID,
  MODE_MANUAL,
  MODE_SEQUENCE,
  MODE_RANDOM,
  MODE_TRIGGER,
  DEFAULT_STEP_BEATS,
} from "@/nodes/midiSwitchShared";

// Source/Nodes/AudioSwitchProcessor.h's triggerInPortId — the fixed,
// non-removable "Trigger In" port Trigger mode's own advance signal
// arrives on. Unlike MidiSwitch's own TRIGGER_IN_PORT_ID, no exclusion-
// by-id is needed when scanning switchable inputs below — Trigger In is
// PortKind::Midi while every growable input is PortKind::Audio, so the
// kind check alone already disambiguates them.
export const TRIGGER_IN_PORT_ID = 10;

export function audioInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "audio" && p.direction === "in");
}

// Mod Clips (NodeKind::ModSwitch) runs on the same engine: its inputs are
// Control In ports 1..MAX_INPUTS. A "mod" port minted on Glide sits above
// Trigger In's id, so the range keeps it out (isSwitchableAudioSwitchInputPort).
export function modInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "control" && p.direction === "in" && p.id >= 1 && p.id <= MAX_INPUTS);
}

// Whichever input set the node has: an Audio Clips node has no Control
// inputs in 1..8 and a Mod Clips node no Audio inputs, so the union is exact.
export function engineInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return [...audioInputPorts(ports), ...modInputPorts(ports)];
}

export function triggerInPort(ports: PortDescriptor[]): PortDescriptor | undefined {
  return ports.find((p) => p.kind === "midi" && p.direction === "in" && p.id === TRIGGER_IN_PORT_ID);
}

// A rotation/weight entry for an input port that's since been removed
// (the node shrank, or the port list simply hasn't grown that far yet) is
// meaningless to show or edit — same "reject silently" convention
// midiSwitchShared.ts's own analogue uses.
export function rotationForExistingInputs(
  rotation: MidiSwitchRotationStep[],
  ports: PortDescriptor[],
): MidiSwitchRotationStep[] {
  const validPorts = new Set(engineInputPorts(ports).map((p) => p.id));
  return rotation.filter((step) => validPorts.has(step.inputPort));
}

export function weightsForExistingInputs(
  weights: MidiSwitchInputWeight[],
  ports: PortDescriptor[],
): MidiSwitchInputWeight[] {
  const byPort = new Map(weights.map((w) => [w.inputPort, w]));
  // Every currently-declared input always gets a row (defaulting to weight
  // 1) rather than only showing inputs that already have an authored
  // weight — a freshly-grown input should be immediately pickable, not
  // silently excluded from Random until the user notices it's missing.
  return engineInputPorts(ports).map((p) => byPort.get(p.id) ?? { inputPort: p.id, weight: DEFAULT_WEIGHT });
}
