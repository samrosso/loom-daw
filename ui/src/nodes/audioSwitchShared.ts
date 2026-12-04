/**
 * Pure helpers for AudioSwitchNode, like midiSwitchShared.ts.
 */
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, PortDescriptor } from "@/types";
import { DEFAULT_WEIGHT } from "@/nodes/midiSwitchShared";

// Source/Nodes/AudioSwitchProcessor.h's maxInputs/minInputs.
export const MAX_INPUTS = 8;
export const MIN_INPUTS = 1;

// Shared with the MIDI Clips node.
export {
  SWITCH_STOP_PORT_ID,
  SWITCH_RESUME_PORT_ID,
  MODE_MANUAL,
  MODE_SEQUENCE,
  MODE_RANDOM,
  MODE_TRIGGER,
  DEFAULT_STEP_BEATS,
} from "@/nodes/midiSwitchShared";

// Trigger In. A Midi port, so kind filtering suffices.
export const TRIGGER_IN_PORT_ID = 10;

export function audioInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "audio" && p.direction === "in");
}

// Mod Clips inputs are Control ports 1..MAX_INPUTS.
// A Glide "mod" port sits above the range.
export function modInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "control" && p.direction === "in" && p.id >= 1 && p.id <= MAX_INPUTS);
}

// Audio or Control inputs, whichever the node has.
export function engineInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return [...audioInputPorts(ports), ...modInputPorts(ports)];
}

export function triggerInPort(ports: PortDescriptor[]): PortDescriptor | undefined {
  return ports.find((p) => p.kind === "midi" && p.direction === "in" && p.id === TRIGGER_IN_PORT_ID);
}

// Entries for removed inputs are ignored.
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
  // Every input gets a row, defaulting to weight 1.
  return engineInputPorts(ports).map((p) => byPort.get(p.id) ?? { inputPort: p.id, weight: DEFAULT_WEIGHT });
}
