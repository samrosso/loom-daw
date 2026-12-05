// Transport: tempo, play/stop and the metronome.

import * as bridge from "@/bridge";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";
import type { StopResult } from "@/types";

export interface TransportSlice {
  tempo: number;   // M10
  // Mirrors TransportState::isPlaying().
  isPlaying: boolean;
  // Click toggle, stored per machine.
  metronomeEnabled: boolean;

  setTempo: (bpm: number) => Promise<void>;

  // Transport play/stop
  play: () => Promise<void>;
  stop: () => Promise<void>;
  // Ctrl+Space: pause, or resume from the stop spot.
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
  // syncState() suffices: it reads back the clamped tempo.
  setTempo: async (bpm) => {
    await bridge.setTempo(bpm);
    await get().syncState();
  },

  // syncState(): a full refetch froze large graphs.
  play: async () => {
    set({ isPlaying: true });
    await bridge.play();
    await get().syncState();
  },

  // stop() patches edited nodes. Takes also refetch arrangement.
  stop: async () => {
    set({ isPlaying: false });
    await applyStopResult(await bridge.stop(), set, get);
  },

  // Pause keeps the play head.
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

  // Optimistic, then the backend wins.
  toggleMetronome: async () => {
    const next = !get().metronomeEnabled;
    set({ metronomeEnabled: next });
    set({ metronomeEnabled: await bridge.setMetronomeEnabled(next) });
  },
});
