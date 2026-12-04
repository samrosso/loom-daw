/**
 * Pure data helpers for MidiSwitchNode — a MIDI source switcher
 * (Source/Nodes/MidiSwitchProcessor.h). Split out from the component file
 * the same way sequencerShared.ts/pianoRollShared.tsx are split from their
 * own nodes, even though nothing else consumes this yet.
 */
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, PortDescriptor } from "@/types";

// Source/Nodes/MidiSwitchProcessor.h's MidiSwitchState::maxInputs/minInputs.
export const MAX_INPUTS = 8;
export const MIN_INPUTS = 1;

// Source/Graph/GraphTypes.h's switchStopPortId: the Stop pick, queued
// through queueMidiSwitchInput/queueAudioSwitchInput like a real input, and
// reported back as pendingInput while it waits for the grid boundary.
// Shared by both clip nodes.
export const SWITCH_STOP_PORT_ID = 0xffff;

// GraphTypes.h's switchResumeSequencePortId: ends Sequence mode's live state
// at the next Quantize boundary. Queued like a real input.
export const SWITCH_RESUME_PORT_ID = 0xfffe;

export const MODE_MANUAL = 0;
export const MODE_SEQUENCE = 1;
export const MODE_RANDOM = 2;
export const MODE_TRIGGER = 3;

// A fresh Sequence step lasts one bar.
export const DEFAULT_STEP_BEATS = 4;
export const DEFAULT_WEIGHT = 1;

// Source/Nodes/MidiSwitchProcessor.h's MidiSwitchOutputProcessor::
// triggerInPortId — the fixed, non-removable "Trigger In" port Trigger
// mode's own advance signal arrives on. Kind/direction-wise it's a Midi-In
// port like every numbered switchable input, so every place that scans
// "this node's switchable inputs" needs to exclude it explicitly.
export const TRIGGER_IN_PORT_ID = 9;

export function midiInputPorts(ports: PortDescriptor[]): PortDescriptor[] {
  return ports.filter((p) => p.kind === "midi" && p.direction === "in" && p.id !== TRIGGER_IN_PORT_ID);
}

export function triggerInPort(ports: PortDescriptor[]): PortDescriptor | undefined {
  return ports.find((p) => p.kind === "midi" && p.direction === "in" && p.id === TRIGGER_IN_PORT_ID);
}

// A rotation/weight entry for an input port that's since been removed
// (the node shrank, or the port list simply hasn't grown that far yet) is
// meaningless to show or edit — same "reject silently" convention the
// backend's own FileBrowserListing/listConfiguredRoots already use
// for a vanished folder.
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
  // Every currently-declared input always gets a row (defaulting to weight
  // 1) rather than only showing inputs that already have an authored
  // weight — a freshly-grown input should be immediately pickable, not
  // silently excluded from Random until the user notices it's missing.
  return midiInputPorts(ports).map((p) => byPort.get(p.id) ?? { inputPort: p.id, weight: DEFAULT_WEIGHT });
}
