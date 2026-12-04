// Transport: tempo, play/stop and the metronome.

import * as bridge from "@/bridge";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";
import type { StopResult } from "@/types";

export interface TransportSlice {
  tempo: number;   // M10
  // Transport play/stop — mirrors TransportState::isPlaying(), refreshed the
  // same way tempo is (refresh() after every play()/stop() call).
  isPlaying: boolean;
  // The toolbar's click toggle, mirrored from the engine (Metronome.h).
  // Per machine, written through to AppSettings by the backend.
  metronomeEnabled: boolean;

  setTempo: (bpm: number) => Promise<void>;

  // Transport play/stop
  play: () => Promise<void>;
  stop: () => Promise<void>;
  // Ctrl+Space: pause while playing, resume from the stop spot otherwise.
  togglePause: () => Promise<void>;
  fetchMetronome: () => Promise<void>;
  toggleMetronome: () => Promise<void>;
}

async function applyStopResult(result: StopResult, set: StoreSet, get: StoreGet): Promise<void> {
  if (result.changed) void get().fetchArrangement();
  const patch = result.patch;
  if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
  else await get().syncState();
}

export const createTransportSlice = (set: StoreSet, get: StoreGet): TransportSlice => ({
  tempo: 120,
  isPlaying: false,  // matches TransportState's own default
  metronomeEnabled: false,   // AppSettings' default
  // syncState(), not refresh(): tempo is one of syncState's own scalars (and
  // it reads back the backend's 20..300 clamp), and no node descriptor
  // carries anything tempo-derived.
  setTempo: async (bpm) => {
    await bridge.setTempo(bpm);
    await get().syncState();
  },

  // syncState(), not refresh(): play() changes no node descriptor, and a
  // full getGraphState() refetch on a large graph froze the UI for as long
  // as the walk took, on every Play click.
  play: async () => {
    set({ isPlaying: true });
    await bridge.play();
    await get().syncState();
  },

  // No full refresh(): stop() reports a NodePatch over the nodes it edited
  // (a MidiRecorder take, a Resampler section). An automation or switch
  // take only touches the arrangement, refetched whenever a take landed.
  stop: async () => {
    set({ isPlaying: false });
    await applyStopResult(await bridge.stop(), set, get);
  },

  // Same bookkeeping as play() and stop(): pause is a Stop that keeps
  // the play head, resume a Play from the spot the last Stop left.
  togglePause: async () => {
    if (get().isPlaying) {
      set({ isPlaying: false });
      await applyStopResult(await bridge.pause(), set, get);
    } else {
      set({ isPlaying: true });
      await bridge.resume();
      await get().syncState();
    }
  },

  fetchMetronome: async () => {
    set({ metronomeEnabled: await bridge.getMetronomeEnabled() });
  },

  // Optimistic, then the backend's answer wins. No refresh: nothing in the
  // graph or the project changes.
  toggleMetronome: async () => {
    const next = !get().metronomeEnabled;
    set({ metronomeEnabled: next });
    set({ metronomeEnabled: await bridge.setMetronomeEnabled(next) });
  },
});
