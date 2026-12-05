/**
 * Sync source and live status.
 * "sync-state" pushes only when it changes.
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
