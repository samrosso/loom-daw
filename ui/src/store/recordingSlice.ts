// Recorder, MIDI Recorder and Resampler: live waveforms, take history,
// sections and export.

import * as bridge from "@/bridge";
import { liveStore, publish } from "@/live/liveStore";
import type { MidiRecorderTake, RecorderTake, SampleWaveformWindow } from "@/types";
import { applyGraphDelta, patchNodeDescriptor, nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

// Which nodes have a getRecorderWaveform()/getResamplerWaveform() fetch in
// flight, so a slow response can't race a faster one issued after it (see
// syncRecorderWaveform). Module scope for the same reason as the flag above:
// guarding it through zustand cost two set() calls per node per 30Hz tick.
const recorderWaveformFetchInFlight = new Set<number>();
const resamplerWaveformFetchInFlight = new Set<number>();

export interface RecordingSlice {
  // The ~30Hz push data (transport position, per-edge levels, LFO/envelope
  // phases, node playheads, meter/recorder/resampler readouts, modulated param
  // values) is deliberately NOT in this store: a zustand set() runs every
  // subscribed selector in the app, and a tick made about fifteen of them. It
  // lives in live/liveStore.ts, keyed so a tick wakes only the consumers of
  // values that changed. subscribeToBridgeEvents() below publishes there.

  // Recorder live waveform (RecorderNode.tsx): accumulated from
  // bridge.getRecorderWaveform() deltas, triggered by syncRecorderWaveform
  // whenever the recorder-state-update push above reports new buckets or a
  // new generation — see that action's own comment. The accumulated buckets
  // live in the live store (its recorderWaveforms channel), not here: they
  // grow during a take, and a zustand set() per delta would run every
  // selector in the app.
  syncRecorderWaveform: (nodeId: number, bucketCount: number, generation: number) => Promise<void>;

  // Recorder take history + export (RecorderNode.tsx) — thin passthroughs,
  // same "component fetches on demand, store doesn't cache" shape
  // getSampleWaveformWindow already uses just below,
  // since (unlike the waveform above) there's no 30Hz signal to react to —
  // the component itself decides when to refetch (mount, or a take just
  // finishing).
  getRecorderTakeHistory: (nodeId: number) => Promise<RecorderTake[]>;
  exportRecorderTake: (nodeId: number, takeIndex: number) => Promise<boolean>;

  // MidiRecorder take history/export-to-Piano-Roll/export-to-file (MidiRecorderNode.tsx) — same
  // "component fetches on demand, store doesn't cache" shape as
  // getRecorderTakeHistory/exportRecorderTake above.
  getMidiRecorderTakeHistory: (nodeId: number) => Promise<MidiRecorderTake[]>;
  // Returns the new Piano Roll's id, or 0 on failure (surfaced via lastError).
  createPianoRollFromMidiRecorderTake: (nodeId: number, takeIndex: number) => Promise<number>;
  exportMidiRecorderTake: (nodeId: number, takeIndex: number) => Promise<boolean>;

  // Resampler live waveform (ResamplerNode.tsx) — recorderWaveforms' exact
  // counterpart (live store channel resamplerWaveforms); see
  // syncRecorderWaveform's own comment for the accumulate-deltas/
  // guard-overlapping-fetches shape this mirrors.
  syncResamplerWaveform: (nodeId: number, bucketCount: number, generation: number) => Promise<void>;

  // Resampler section navigation/trigger/convert (ResamplerNode.tsx) — each
  // refreshes on success (unlike the plain fetch-and-return
  // getRecorderTakeHistory above) since these mutate the node's own
  // resamplerSections/resamplerSelectedSection descriptor fields, which
  // ride ordinary GraphState, not a push event.
  setResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  deleteResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  renameResamplerSection: (nodeId: number, index: number, name: string) => Promise<boolean>;
  triggerResamplerPlayback: (nodeId: number, on: boolean) => Promise<void>;
  convertResamplerToSampler: (nodeId: number, replace: boolean) => Promise<number>;
  exportResamplerSection: (nodeId: number, index: number) => Promise<boolean>;
  // A stored section's decoded peaks + the upstream latency the "Auto"
  // button seeds Start Offset from — both plain fetch-and-return (no store
  // caching, no refresh), same shape getRecorderTakeHistory above uses:
  // neither mutates anything, and both change only when the caller asks for
  // a different section/graph shape, so there is nothing to poll for.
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

  // Same graph-delta apply addPianoRollFromMidi uses: one new node lands.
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

  // Resampler section navigation/trigger/convert — same "the mutation lands
  // server-side, pick up the result" shape loadSample uses.
  // Select and delete apply the backend's NodePatch (this node only), for
  // the reason spelled out on loadSample above: each changes
  // descriptor data this node
  // actually renders (resamplerSections and/or resamplerSelectedSection -
  // ResamplerNode.tsx reads both straight off `data`, never off the 30Hz
  // push), and none patches that data locally first. With syncState() they
  // were silent no-ops on screen: selecting, renaming, or deleting a section
  // left the strip showing exactly what it showed before.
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

  // The exception to the comment above: a rename changes only that one
  // section's name. Count and selection are untouched, so the Section
  // param GraphModel::setResamplerSections rebuilds comes out identical.
  // Patched locally on success, then syncState().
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

  // No refresh - this bypasses the param/undo/persistence system entirely,
  // same "auditioning must never touch graph state" contract
  // ResamplerPlaybackProcessor::triggerFromUi's own comment establishes.
  triggerResamplerPlayback: async (nodeId, on) => {
    await bridge.triggerResamplerPlayback(nodeId, on);
  },

  // NOT syncState(): this ADDS a whole Sampler node (and, in replace mode,
  // removes this one and rewires its edges onto it), which is precisely the
  // kind of change syncState() cannot see. The new Sampler was being created
  // correctly, landing in the live graph and in the saved project - it
  // simply never appeared on the canvas until some later, unrelated action
  // happened to call refresh(). The bridge now returns a GraphDelta covering
  // all of that, so it's patched in like addNodeAt. Replace mode on a
  // Resampler exposing params to its parent Group drops those mirror knobs:
  // the delta's updatedNodes carries the ancestor Groups, and only the
  // arrangement is refetched, for a lane that targeted a dropped mirror.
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

  // Resampler live waveform accumulator - syncRecorderWaveform's exact
  // analogue, see that action's own comment for the accumulate-deltas/
  // guard-overlapping-fetches rationale.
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

      // The capture may have crossed a Length boundary between the push
      // that triggered this fetch and the fetch landing, which starts a new
      // segment and bumps the generation. `knownCount` was measured against
      // the OLDER generation, so the delta that came back describes
      // different audio entirely: adopting it would relabel the previous
      // segment's buckets as this one's and then freeze, since every later
      // push reports a count below that inflated length and takes the
      // "nothing new" early-out above.
      //
      // Dropping it is enough to self-correct: the next 30Hz push carries
      // the new generation, knownCount resets to 0, and the whole segment
      // is refetched one tick later. Structurally load-bearing since the
      // length-slicing rework - the generation now bumps at every segment
      // boundary rather than once per capture, so this race comes up on
      // every take rather than being a theoretical one.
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

  // Recorder live waveform accumulator — see this action's own type-level
  // comment. Fetches only the delta since what's already stored (or
  // everything, from 0, if `generation` doesn't match — a new take
  // started). Guards against overlapping fetches for the same node
  // (recorder-state-update fires every ~33ms; a slow response to an older
  // request must never stomp a newer one) with an in-flight set, and
  // applies the result only if the stored baseline hasn't moved on since
  // the fetch was issued — otherwise silently drops it, trusting the next
  // 30Hz tick to issue a fresh, correct fetch instead.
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
