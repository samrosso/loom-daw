/**
 * Pure helpers for AudioSwitchNode, like midiSwitchShared.ts.
 */
import type { PortDescriptor } from "@/types";
import { MAX_INPUTS, switchInputHelpers } from "@/nodes/switchShared";

export { MAX_INPUTS, MIN_INPUTS } from "@/nodes/switchShared";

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

export const { triggerInPort, rotationForExistingInputs, weightsForExistingInputs } = switchInputHelpers(
  engineInputPorts,
  TRIGGER_IN_PORT_ID
);
