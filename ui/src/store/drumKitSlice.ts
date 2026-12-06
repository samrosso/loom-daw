// Drum Kit pads: samples, names, reverse, outputs and audition.
// Drum Synth: Type change and audition.

import * as bridge from "@/bridge";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface DrumKitSlice {
  // Multi-file loads resolve to the count that found no pad.
  loadDrumPadSample: (nodeId: number, pad: number, path: string) => Promise<void>;
  loadDrumPadSamples: (nodeId: number, pad: number, paths: string[]) => Promise<number>;
  chooseDrumPadSample: (nodeId: number, pad: number) => Promise<number>;
  clearDrumPad: (nodeId: number, pad: number) => Promise<void>;
  renameDrumPad: (nodeId: number, pad: number, name: string) => Promise<void>;
  setDrumPadReverse: (nodeId: number, pad: number, on: boolean) => Promise<void>;
  setDrumPadOutput: (nodeId: number, pad: number, toPort: boolean) => Promise<void>;
  // Plays a pad: no undo step, no state change.
  auditionDrumPad: (nodeId: number, pad: number, velocity: number, on: boolean) => Promise<void>;
  setDrumSynthType: (nodeId: number, type: number) => Promise<void>;
  auditionDrumSynth: (nodeId: number, note: number, velocity: number) => Promise<void>;
}

export const createDrumKitSlice = (set: StoreSet, _get: StoreGet): DrumKitSlice => ({
  loadDrumPadSample: async (nodeId, pad, path) => {
    const patch = await bridge.loadDrumPadSample(nodeId, pad, path);
    if (!patch) {
      set({ lastError: "Failed to load the sample onto the pad — the file may be missing or unreadable." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  loadDrumPadSamples: async (nodeId, pad, paths) => {
    const patch = await bridge.loadDrumPadSamples(nodeId, pad, paths);
    if (!patch) {
      set({ lastError: "Failed to load the samples onto the pads." });
      return paths.length;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    return patch.skipped;
  },

  chooseDrumPadSample: async (nodeId, pad) => {
    const patch = await bridge.chooseDrumPadSample(nodeId, pad);
    if (!patch) return 0;
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    return patch.skipped;
  },

  clearDrumPad: async (nodeId, pad) => {
    const patch = await bridge.clearDrumPad(nodeId, pad);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  renameDrumPad: async (nodeId, pad, name) => {
    const patch = await bridge.renameDrumPad(nodeId, pad, name);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  setDrumPadReverse: async (nodeId, pad, on) => {
    const patch = await bridge.setDrumPadReverse(nodeId, pad, on);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  setDrumPadOutput: async (nodeId, pad, toPort) => {
    const patch = await bridge.setDrumPadOutput(nodeId, pad, toPort);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  auditionDrumPad: async (nodeId, pad, velocity, on) => {
    await bridge.auditionDrumPad(nodeId, pad, velocity, on);
  },

  setDrumSynthType: async (nodeId, type) => {
    const patch = await bridge.setDrumSynthType(nodeId, type);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  auditionDrumSynth: async (nodeId, note, velocity) => {
    await bridge.auditionDrumSynth(nodeId, note, velocity);
  },
});
