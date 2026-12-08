/**
 * Input helpers for the Audio, Mod and MIDI Clips nodes.
 * Each kind passes its input filter and Trigger In id.
 */
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, PortDescriptor } from "@/types";

// maxInputs/minInputs of AudioSwitchProcessor.h and MidiSwitchProcessor.h.
export const MAX_INPUTS = 8;
export const MIN_INPUTS = 1;

const DEFAULT_WEIGHT = 1;

export function switchInputHelpers(inputPorts: (ports: PortDescriptor[]) => PortDescriptor[], triggerInPortId: number) {
  return {
    triggerInPort(ports: PortDescriptor[]): PortDescriptor | undefined {
      return ports.find((p) => p.kind === "midi" && p.direction === "in" && p.id === triggerInPortId);
    },

    // Entries for removed inputs are ignored.
    rotationForExistingInputs(rotation: MidiSwitchRotationStep[], ports: PortDescriptor[]): MidiSwitchRotationStep[] {
      const validPorts = new Set(inputPorts(ports).map((p) => p.id));
      return rotation.filter((step) => validPorts.has(step.inputPort));
    },

    // Every input gets a row, defaulting to weight 1.
    weightsForExistingInputs(weights: MidiSwitchInputWeight[], ports: PortDescriptor[]): MidiSwitchInputWeight[] {
      const byPort = new Map(weights.map((w) => [w.inputPort, w]));
      return inputPorts(ports).map((p) => byPort.get(p.id) ?? { inputPort: p.id, weight: DEFAULT_WEIGHT });
    },
  };
}
