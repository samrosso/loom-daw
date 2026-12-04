/**
 * Settings > Sync state: what leads Loom's tempo (internal, Ableton Link or
 * an external MIDI clock) and its live status. Its own small store, fed by
 * the "sync-state" push, which SyncBridge only sends when it changes. The
 * Sync tab and the toolbar BPM field read it.
 */
import { create } from "zustand";
import * as bridge from "@/bridge";
import type { SyncSettings, ExternalSyncState } from "@/bridge";

interface SyncStore {
  state: ExternalSyncState | null;
  settings: SyncSettings | null;
  fetchSettings: () => Promise<void>;
  updateSettings: (patch: Parameters<typeof bridge.setSyncSettings>[0]) => Promise<SyncSettings>;
}

export const useSyncStore = create<SyncStore>((set) => ({
  state: null,
  settings: null,
  fetchSettings: async () => {
    const settings = await bridge.getSyncSettings();
    set({ settings, state: settings.state });
  },
  updateSettings: async (patch) => {
    const settings = await bridge.setSyncSettings(patch);
    set({ settings, state: settings.state });
    return settings;
  },
}));

bridge.onSyncState((state) => useSyncStore.setState({ state }));
