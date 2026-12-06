// MIDI controller mapping: MIDI Learn, the mapping list and the MIDI panel.

import * as bridge from "@/bridge";
import type { MidiLearnStateEvent, MidiMapping, MidiTakeoverMode } from "@/types";
import { flushPreviews, queuePreview } from "./previewCoalescer";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface MidiSlice {
  // The control listening for MIDI Learn. Push-only, ~30Hz.
  midiLearnState: MidiLearnStateEvent;
  // Refetched when a learn session ends, not pushed.
  midiMappings: MidiMapping[];

  // Recent controller activity, drives the toolbar LED.
  midiControllerActive: boolean;

  // Starts or cancels a session. State arrives by push.
  startMidiLearn: (nodeId: number, paramId: number) => Promise<void>;
  // For a switch input row.
  startMidiLearnForSwitchInput: (nodeId: number, portId: number) => Promise<void>;
  // For a Button Macro row.
  startMidiLearnForButtonMacro: (nodeId: number, portId: number) => Promise<void>;
  // For a Drum Kit pad.
  startMidiLearnForDrumPad: (nodeId: number, pad: number) => Promise<void>;
  cancelMidiLearn: () => Promise<void>;
  fetchMidiMappings: () => Promise<void>;

  // Commit is undoable. Live variant only previews.
  setMidiMappingAmount: (mappingId: number, amount: number) => Promise<void>;
  setMidiMappingAmountLive: (mappingId: number, amount: number) => void;
  setMidiMappingUnipolar: (mappingId: number, unipolar: boolean) => Promise<void>;

  // Discrete commits for takeover and Rel.
  setMidiMappingTakeoverMode: (mappingId: number, mode: MidiTakeoverMode) => Promise<void>;
  setMidiMappingRelative: (mappingId: number, relative: boolean) => Promise<void>;

  // The "Mom" toggle for note targets.
  setMidiMappingMomentary: (mappingId: number, momentary: boolean) => Promise<void>;

  // Remove refetches the list. Relearn arrives by push.
  removeMidiMapping: (mappingId: number) => Promise<void>;
  startMidiRelearn: (mappingId: number) => Promise<void>;
}

export const createMidiSlice = (set: StoreSet, get: StoreGet): MidiSlice => ({
  midiLearnState: { active: false },
  midiMappings: [],
  midiControllerActive: false,
  startMidiLearn: async (nodeId, paramId) => {
    await bridge.startMidiLearn(nodeId, paramId);
    // State arrives with the next push.
  },

  startMidiLearnForSwitchInput: async (nodeId, portId) => {
    await bridge.startMidiLearnForSwitchInput(nodeId, portId);
    // Push is authoritative.
  },

  startMidiLearnForButtonMacro: async (nodeId, portId) => {
    await bridge.startMidiLearnForButtonMacro(nodeId, portId);
    // Push is authoritative.
  },

  startMidiLearnForDrumPad: async (nodeId, pad) => {
    await bridge.startMidiLearnForDrumPad(nodeId, pad);
    // Push is authoritative.
  },

  cancelMidiLearn: async () => {
    await bridge.cancelMidiLearn();
  },

  fetchMidiMappings: async () => {
    const mappings = await bridge.getMidiMappings();
    set({ midiMappings: mappings });
  },

  setMidiMappingAmount: async (mappingId, amount) => {
    flushPreviews();
    await bridge.setMidiMappingAmount(mappingId, amount);
    // Already patched optimistically by the live setter.
  },

  setMidiMappingAmountLive: (mappingId, amount) => {
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, amount })),
    }));
    queuePreview(`m${mappingId}`, () => void bridge.previewMidiMappingAmount(mappingId, amount));
  },

  setMidiMappingUnipolar: async (mappingId, unipolar) => {
    await bridge.setMidiMappingUnipolar(mappingId, unipolar);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, unipolar })),
    }));
  },

  setMidiMappingTakeoverMode: async (mappingId, mode) => {
    await bridge.setMidiMappingTakeoverMode(mappingId, mode);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, takeoverMode: mode })),
    }));
  },

  setMidiMappingRelative: async (mappingId, relative) => {
    await bridge.setMidiMappingRelative(mappingId, relative);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, relative })),
    }));
  },

  setMidiMappingMomentary: async (mappingId, momentary) => {
    await bridge.setMidiMappingMomentary(mappingId, momentary);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, momentary })),
    }));
  },

  removeMidiMapping: async (mappingId) => {
    await bridge.removeMidiMapping(mappingId);
    await get().fetchMidiMappings();
  },

  startMidiRelearn: async (mappingId) => {
    await bridge.startMidiRelearn(mappingId);
    // State arrives with the next push.
  },
});
