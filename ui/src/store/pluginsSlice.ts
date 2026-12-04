// Plugin nodes: scanning, folders, instantiation, editor windows, buses,
// crash simulation and restart.

import * as bridge from "@/bridge";
import type { AvailablePluginDescriptor } from "@/types";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface PluginsSlice {
  // M5, §5/§6.2. Keyed by node id — not part of NodeDescriptor because it
  // isn't graph state; it's purely "is that window currently visible",
  // driven entirely by the plugin-gui-state push event (see
  // subscribeToBridgeEvents) rather than local component state, so a
  // titlebar-close is reflected here the same way a bridge-driven hide is.
  pluginGuiOpen: Record<number, boolean>;

  // M10: true while a restartPlugin() call is in flight for that node id —
  // ProjectController::restartPlugin blocks the message thread for up to
  // ~10s in the worst case (same as the initial sandboxed load), so without
  // this the "Restart" button just looks unresponsive for that whole time.
  // Local-only (not server state) — cleared as soon as the call resolves,
  // one way or the other.
  restarting: Record<number, boolean>;

  // §8, M10 polish: the Settings panel's folder list, and the background
  // sweep's live catalogue — see PluginDeviceNode.tsx's picker and
  // Settings.tsx. `scanning`/`scannedCount` mirror the last "plugin-scan-
  // progress" push event (subscribeToBridgeEvents); `availablePlugins`
  // mirrors it too, so the picker doesn't need its own separate fetch while
  // a scan is running.
  pluginFolders: string[];
  availablePlugins: AvailablePluginDescriptor[];
  scanning: boolean;

  // M5, §5/§6.2
  showPluginGui: (nodeId: number) => Promise<void>;
  hidePluginGui: (nodeId: number) => Promise<void>;
  // M11: enables/disables one of a plugin's declared secondary input buses
  // (e.g. sidechain) — see PluginDeviceNode.tsx's bus toggle.
  setPluginBusEnabled: (nodeId: number, busIndex: number, enabled: boolean) => Promise<void>;

  // §8, M10 polish: fills in a node the "Plugin" palette entry already
  // added empty. Mirrors restartPlugin's "local loading flag while the
  // (bounded) native call is in flight" pattern — nodeId keys
  // `instantiating` the same way it keys `restarting`. Unlike restartPlugin,
  // the native call no longer blocks the message thread while it runs (see
  // bridge.ts's instantiatePlugin comment), so this flag is what makes the
  // wait visible in the UI instead of the whole app looking frozen.
  instantiating: Record<number, boolean>;
  instantiatePlugin: (nodeId: number, pluginId: string, sandboxed: boolean, joinNodeAdd?: boolean) => Promise<void>;
  fetchPluginFolders: () => Promise<void>;
  setPluginFolders: (folders: string[]) => Promise<void>;
  browsePluginFolder: () => Promise<string | null>;
  fetchAvailablePlugins: () => Promise<void>;
  // Favorites: stars/unstars a plugin, then re-fetches the catalogue so the
  // picker immediately reflects both the flag and the new favorites-first
  // order (getAvailablePlugins() already sorts server-side) — see
  // PluginDeviceNode.tsx's PluginPicker.
  setPluginFavorite: (pluginId: string, favorite: boolean) => Promise<void>;
  // M9, §5.3/§8
  simulatePluginCrash: (nodeId: number) => Promise<void>;
  restartPlugin: (nodeId: number) => Promise<void>;
}

export const createPluginsSlice = (set: StoreSet, get: StoreGet): PluginsSlice => ({
  pluginGuiOpen: {},
  restarting: {},
  pluginFolders: [],
  availablePlugins: [],
  scanning: false,
  instantiating: {},
  showPluginGui: async (nodeId) => {
    await bridge.showPluginGui(nodeId);
    // No refresh() — the resulting state arrives via the plugin-gui-state
    // push event (subscribeToBridgeEvents), which is also what fires if the
    // user closes the window from its own titlebar instead.
  },

  hidePluginGui: async (nodeId) => {
    await bridge.hidePluginGui(nodeId);
  },

  // NodePatch, not refresh(): the plugin's rebuilt port list plus any wire
  // the toggle orphaned. Surviving wires are never rewritten backend-side
  // (GraphModel::setNodePorts only drops), so the patch is exact.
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
      // The loaded node's NodePatch, not refresh(): a refetch walks every
      // param of every plugin, which is exactly what grows with a big project.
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
    // No refresh() — the resulting state arrives via the plugin-crashed
    // push event (subscribeToBridgeEvents), same rationale as
    // showPluginGui's own comment: the crash is asynchronous from this
    // call's point of view (ChildProcessCoordinator::handleConnectionLost
    // fires once the kill is actually confirmed), not immediate.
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
