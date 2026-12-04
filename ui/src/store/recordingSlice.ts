// Recorder, MIDI Recorder and Resampler state.

import * as bridge from "@/bridge";
import { liveStore, publish } from "@/live/liveStore";
import type { MidiRecorderTake, RecorderTake, SampleWaveformWindow } from "@/types";
import { applyGraphDelta, patchNodeDescriptor, nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

// Guards overlapping fetches. Not in zustand: too costly per tick.
const recorderWaveformFetchInFlight = new Set<number>();
const resamplerWaveformFetchInFlight = new Set<number>();

export interface RecordingSlice {
  // 30Hz data lives in live/liveStore.ts, not here.
  // A zustand set() runs every selector.

  // Fetches waveform deltas into the live store.
  syncRecorderWaveform: (nodeId: number, bucketCount: number, generation: number) => Promise<void>;

  // Fetched on demand, never cached.
  getRecorderTakeHistory: (nodeId: number) => Promise<RecorderTake[]>;
  exportRecorderTake: (nodeId: number, takeIndex: number) => Promise<boolean>;

  // Fetched on demand, never cached.
  getMidiRecorderTakeHistory: (nodeId: number) => Promise<MidiRecorderTake[]>;
  // Returns the new Piano Roll id, or 0.
  createPianoRollFromMidiRecorderTake: (nodeId: number, takeIndex: number) => Promise<number>;
  exportMidiRecorderTake: (nodeId: number, takeIndex: number) => Promise<boolean>;

  // Resampler counterpart of syncRecorderWaveform.
  syncResamplerWaveform: (nodeId: number, bucketCount: number, generation: number) => Promise<void>;

  // These change descriptor fields, so they refresh.
  setResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  deleteResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  renameResamplerSection: (nodeId: number, index: number, name: string) => Promise<boolean>;
  triggerResamplerPlayback: (nodeId: number, on: boolean) => Promise<void>;
  convertResamplerToSampler: (nodeId: number, replace: boolean) => Promise<number>;
  exportResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  // Peaks plus upstream latency for "Auto" Start Offset.
  getResamplerSectionWaveform: (
    nodeId: number,
    index: number,
    buckets: number
  ) => Promise<SampleWaveformWindow>;
  getResamplerAutoStartOffset: (nodeId: number) => Promise<number>;
}

export const createRecordingSlice = (set: StoreSet, get: StoreGet): RecordingSlice => ({
  getRecorderTakeHistory: async (nodeId) => bridge.getRecorderTakeHistory(nodeId),

  exportRecorderTake: async (nodeId, takeIndex) => bridge.exportRecorderTake(nodeId, takeIndex),

  getMidiRecorderTakeHistory: async (nodeId) => bridge.getMidiRecorderTakeHistory(nodeId),

  // One new node, applied by delta.
  createPianoRollFromMidiRecorderTake: async (nodeId, takeIndex) => {
    const delta = await bridge.createPianoRollFromMidiRecorderTake(nodeId, takeIndex);
    if (!delta || typeof delta === "number" || !delta.newNodeId) {
      set({ lastError: "Failed to turn that take into a Piano Roll." });
      return 0;
    }
    const { nodes, edges } = get();
    const patched = applyGraphDelta(delta, nodes, edges);
    set({
      nodes: patched.nodes,
      edges: patched.edges,
      canUndo: delta.canUndo,
      canRedo: delta.canRedo,
      tempo: delta.tempo,
      isPlaying: delta.isPlaying,
    });
    return delta.newNodeId;
  },

  exportMidiRecorderTake: async (nodeId, takeIndex) => bridge.exportMidiRecorderTake(nodeId, takeIndex),

  // Apply the NodePatch: syncState() would leave the strip stale.
  setResamplerSection: async (nodeId, index) => {
    const patch = await bridge.setResamplerSection(nodeId, index);
    if (!patch) return false;
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    return true;
  },

  deleteResamplerSection: async (nodeId, index) => {
    const patch = await bridge.deleteResamplerSection(nodeId, index);
    if (!patch) return false;
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    return true;
  },

  // A rename only changes a name: patch locally.
  renameResamplerSection: async (nodeId, index, name) => {
    const ok = await bridge.renameResamplerSection(nodeId, index, name);
    if (ok) {
      set((s) => ({
        nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
          ...d,
          resamplerSections: d.resamplerSections?.map((sec, i) => (i === index ? { ...sec, name } : sec)),
        })),
      }));
      await get().syncState();
    }
    return ok;
  },

  // Auditioning must never touch graph state.
  triggerResamplerPlayback: async (nodeId, on) => {
    await bridge.triggerResamplerPlayback(nodeId, on);
  },

  // Adds a node and may rewire, so apply the GraphDelta.
  // Dropped Group mirrors need an arrangement refetch.
  convertResamplerToSampler: async (nodeId, replace) => {
    const source = get().nodes.find((n) => n.id === String(nodeId))?.data;
    const droppedMirrors = replace && (source?.params.some((p) => p.exposedToGroup) ?? true);

    const delta = await bridge.convertResamplerToSampler(nodeId, replace);
    if (!delta || typeof delta === "number" || !delta.newNodeId) return 0;

    if (droppedMirrors) void get().fetchArrangement();
    const { nodes, edges } = get();
    const patched = applyGraphDelta(delta, nodes, edges);
    set({
      nodes: patched.nodes,
      edges: patched.edges,
      canUndo: delta.canUndo,
      canRedo: delta.canRedo,
      tempo: delta.tempo,
      isPlaying: delta.isPlaying,
    });
    return delta.newNodeId;
  },

  exportResamplerSection: async (nodeId, index) => bridge.exportResamplerSection(nodeId, index),

  getResamplerSectionWaveform: async (nodeId, index, buckets) =>
    bridge.getResamplerSectionWaveform(nodeId, index, buckets),

  getResamplerAutoStartOffset: async (nodeId) => bridge.getResamplerAutoStartOffset(nodeId),

  // Like syncRecorderWaveform.
  syncResamplerWaveform: async (nodeId, bucketCount, generation) => {
    if (resamplerWaveformFetchInFlight.has(nodeId)) return;

    const existing = liveStore.get("resamplerWaveforms", nodeId);
    const sameGeneration = existing !== undefined && existing.generation === generation;
    const knownCount = sameGeneration ? existing.minPeaks.length : 0;
    if (sameGeneration && bucketCount <= knownCount) return;

    resamplerWaveformFetchInFlight.add(nodeId);
    try {
      const delta = await bridge.getResamplerWaveform(nodeId, knownCount);
      if (!delta.ok) return;

      // The generation can change while fetching.
      // Drop the stale delta, or the waveform freezes.
      // The next push refetches the whole segment.
      if (delta.generation !== generation) return;

      const current = liveStore.get("resamplerWaveforms", nodeId);
      const stillValidBaseline =
        knownCount === 0 ||
        (current !== undefined && current.generation === generation && current.minPeaks.length === knownCount);
      if (!stillValidBaseline) return;

      const prior = knownCount === 0 ? { minPeaks: [] as number[], maxPeaks: [] as number[] } : current!;
      publish("resamplerWaveforms", {
        ...liveStore.getChannel("resamplerWaveforms"),
        [nodeId]: {
          minPeaks: [...prior.minPeaks, ...delta.minPeaks],
          maxPeaks: [...prior.maxPeaks, ...delta.maxPeaks],
          generation: delta.generation,
        },
      });
    } finally {
      resamplerWaveformFetchInFlight.delete(nodeId);
    }
  },

  // Fetches the delta, or everything on a new generation.
  // Stale results are dropped; the next tick retries.
  syncRecorderWaveform: async (nodeId, bucketCount, generation) => {
    if (recorderWaveformFetchInFlight.has(nodeId)) return;

    const existing = liveStore.get("recorderWaveforms", nodeId);
    const sameGeneration = existing !== undefined && existing.generation === generation;
    const knownCount = sameGeneration ? existing.minPeaks.length : 0;
    if (sameGeneration && bucketCount <= knownCount) return;

    recorderWaveformFetchInFlight.add(nodeId);
    try {
      const delta = await bridge.getRecorderWaveform(nodeId, knownCount);
      if (!delta.ok) return;

      const current = liveStore.get("recorderWaveforms", nodeId);
      const stillValidBaseline =
        knownCount === 0 ||
        (current !== undefined && current.generation === generation && current.minPeaks.length === knownCount);
      if (!stillValidBaseline) return;

      const prior = knownCount === 0 ? { minPeaks: [] as number[], maxPeaks: [] as number[] } : current!;
      publish("recorderWaveforms", {
        ...liveStore.getChannel("recorderWaveforms"),
        [nodeId]: {
          minPeaks: [...prior.minPeaks, ...delta.minPeaks],
          maxPeaks: [...prior.maxPeaks, ...delta.maxPeaks],
          generation: delta.generation,
        },
      });
    } finally {
      recorderWaveformFetchInFlight.delete(nodeId);
    }
  },
});
