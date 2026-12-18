// Plugins: scanning, instantiation, editor windows, buses, crashes.

import * as bridge from "@/bridge";
import type { AvailablePluginDescriptor, FailedPluginScan } from "@/types";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface PluginsSlice {
  // Not graph state: driven by push, so titlebar closes show.
  pluginGuiOpen: Record<number, boolean>;

  // Restart can take ~10s, so show it.
  restarting: Record<number, boolean>;

  // Settings folders and live scan results.
  pluginFolders: string[];
  availablePlugins: AvailablePluginDescriptor[];
  scanning: boolean;
  suggestedPluginFolders: string[];
  failedPluginScans: FailedPluginScan[];

  showPluginGui: (nodeId: number) => Promise<void>;
  hidePluginGui: (nodeId: number) => Promise<void>;
  // Toggles a secondary input bus, e.g. sidechain.
  setPluginBusEnabled: (nodeId: number, busIndex: number, enabled: boolean) => Promise<void>;

  // Fills an empty Plugin node. The call doesn't block,
  // so this flag shows the wait.
  instantiating: Record<number, boolean>;
  instantiatePlugin: (nodeId: number, pluginId: string, sandboxed: boolean, joinNodeAdd?: boolean) => Promise<void>;
  fetchPluginFolders: () => Promise<void>;
  setPluginFolders: (folders: string[]) => Promise<void>;
  browsePluginFolder: () => Promise<string | null>;
  fetchAvailablePlugins: () => Promise<void>;
  fetchPluginScanIssues: () => Promise<void>;
  retryFailedPluginScans: () => Promise<void>;
  // Refetches: the server sorts favorites first.
  setPluginFavorite: (pluginId: string, favorite: boolean) => Promise<void>;
  simulatePluginCrash: (nodeId: number) => Promise<void>;
  restartPlugin: (nodeId: number) => Promise<void>;
}

export const createPluginsSlice = (set: StoreSet, get: StoreGet): PluginsSlice => ({
  pluginGuiOpen: {},
  restarting: {},
  pluginFolders: [],
  availablePlugins: [],
  scanning: false,
  suggestedPluginFolders: [],
  failedPluginScans: [],
  instantiating: {},
  showPluginGui: async (nodeId) => {
    await bridge.showPluginGui(nodeId);
    // State arrives by the plugin-gui-state push.
  },

  hidePluginGui: async (nodeId) => {
    await bridge.hidePluginGui(nodeId);
  },

  // Surviving wires are never rewritten, so the patch is exact.
  setPluginBusEnabled: async (nodeId, busIndex, enabled) => {
    const patch = await bridge.setPluginBusEnabled(nodeId, busIndex, enabled);
    if (!patch) {
      await get().syncState();
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  instantiatePlugin: async (nodeId, pluginId, sandboxed, joinNodeAdd = false) => {
    set((s) => ({ instantiating: { ...s.instantiating, [nodeId]: true } }));
    try {
      const result = await bridge.instantiatePlugin(nodeId, pluginId, sandboxed, joinNodeAdd);
      if (result.id === 0) {
        set({ lastError: result.error || "Failed to load the plugin." });
        return;
      }
      // Refetching every plugin's params scales badly.
      const patch = result.patch;
      if (patch) {
        set((s) => nodePatchState(patch, s.nodes, s.edges));
        void get().fetchArrangement();
      } else {
        await get().refresh();
      }
    } finally {
      set((s) => ({ instantiating: { ...s.instantiating, [nodeId]: false } }));
    }
  },

  fetchPluginFolders: async () => {
    const folders = await bridge.getPluginFolders();
    set({ pluginFolders: folders });
  },

  setPluginFolders: async (folders) => {
    await bridge.setPluginFolders(folders);
    set({ pluginFolders: folders });
    await get().fetchPluginScanIssues();
  },

  fetchPluginScanIssues: async () => {
    const [suggestedPluginFolders, failedPluginScans] = await Promise.all([
      bridge.getSuggestedPluginFolders(),
      bridge.getFailedPlugins(),
    ]);
    set({ suggestedPluginFolders, failedPluginScans });
  },

  retryFailedPluginScans: async () => {
    await bridge.retryFailedPluginScans();
  },

  browsePluginFolder: async () => bridge.browsePluginFolder(),

  fetchAvailablePlugins: async () => {
    const plugins = await bridge.getAvailablePlugins();
    set({ availablePlugins: plugins });
  },

  setPluginFavorite: async (pluginId, favorite) => {
    await bridge.setPluginFavorite(pluginId, favorite);
    await get().fetchAvailablePlugins();
  },

  simulatePluginCrash: async (nodeId) => {
    await bridge.simulatePluginCrash(nodeId);
    // The crash arrives later by push.
  },

  restartPlugin: async (nodeId) => {
    set((s) => ({ restarting: { ...s.restarting, [nodeId]: true } }));
    try {
      const patch = await bridge.restartPlugin(nodeId);
      if (!patch) {
        set({ lastError: "Failed to restart the plugin." });
        return;
      }
      set((s) => nodePatchState(patch, s.nodes, s.edges));
    } finally {
      set((s) => ({ restarting: { ...s.restarting, [nodeId]: false } }));
    }
  },
});
