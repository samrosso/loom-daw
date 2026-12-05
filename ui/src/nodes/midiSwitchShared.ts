/**
 * Pure helpers for MidiSwitchNode.
 */
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, PortDescriptor } from "@/types";

// Source/Nodes/MidiSwitchProcessor.h's MidiSwitchState::maxInputs/minInputs.
export const MAX_INPUTS = 8;
export const MIN_INPUTS = 1;

// switchStopPortId: Stop, queued like a real input.
// Reported as pendingInput until the grid boundary.
export const SWITCH_STOP_PORT_ID = 0xffff;

// switchResumeSequencePortId: ends Sequence live state.
export const SWITCH_RESUME_PORT_ID = 0xfffe;

export const MODE_MANUAL = 0;
export const MODE_SEQUENCE = 1;
export const MODE_RANDOM = 2;
export const MODE_TRIGGER = 3;

// A fresh Sequence step lasts one bar.
export const DEFAULT_STEP_BEATS = 4;
export const DEFAULT_WEIGHT = 1;

// Trigger In is also Midi In; exclude explicitly.
export const TRIGGER_IN_PORT_ID = 9;

export function midiInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "midi" && p.direction === "in" && p.id !== TRIGGER_IN_PORT_ID);
}

export function triggerInPort(ports: PortDescriptor[]): PortDescriptor | undefined {
  return ports.find((p) => p.kind === "midi" && p.direction === "in" && p.id === TRIGGER_IN_PORT_ID);
}

// Entries for removed inputs are ignored.
export function rotationForExistingInputs(
  rotation: MidiSwitchRotationStep[],
  ports: PortDescriptor[],
): MidiSwitchRotationStep[] {
  const validPorts = new Set(midiInputPorts(ports).map((p) => p.id));
  return rotation.filter((step) => validPorts.has(step.inputPort));
}

export function weightsForExistingInputs(
  weights: MidiSwitchInputWeight[],
  ports: PortDescriptor[],
): MidiSwitchInputWeight[] {
  const byPort = new Map(weights.map((w) => [w.inputPort, w]));
  // Every input gets a row, defaulting to weight 1.
  return midiInputPorts(ports).map((p) => byPort.get(p.id) ?? { inputPort: p.id, weight: DEFAULT_WEIGHT });
}
