/**
 * Pure helpers for MidiSwitchNode.
 */
import type { PortDescriptor } from "@/types";
import { switchInputHelpers } from "@/nodes/switchShared";

export { MAX_INPUTS, MIN_INPUTS } from "@/nodes/switchShared";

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

// Trigger In is also Midi In; exclude explicitly.
export const TRIGGER_IN_PORT_ID = 9;

export function midiInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "midi" && p.direction === "in" && p.id !== TRIGGER_IN_PORT_ID);
}

export const { triggerInPort, rotationForExistingInputs, weightsForExistingInputs } = switchInputHelpers(
  midiInputPorts,
  TRIGGER_IN_PORT_ID
);
