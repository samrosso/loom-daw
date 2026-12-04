// Node and Group presets.

import * as bridge from "@/bridge";
import type { PresetEntry } from "@/types";
import { applySelection, applyGraphDelta } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface PresetsSlice {
  // Node presets (Source/App/PresetListing.h) — one Palette entry's saved
  // presets, keyed by `${isPlugin ? "plugin" : "kind"}:${groupKey}` and
  // refetched on every fetchPresets() call (a disclosure toggling open),
  // not fetched once globally like availablePlugins above: presets live in
  // potentially hundreds of small per-plugin groups, most never opened in
  // a session.
  presetsByGroupKey: Record<string, PresetEntry[]>;

  // --- Node presets ---
  // Refetches one group's saved presets into presetsByGroupKey — called
  // when a Palette entry's disclosure is toggled open.
  fetchPresets: (groupKey: string, isPlugin: boolean) => Promise<void>;
  // Snapshots nodeId's current state to a new preset (see bridge.savePreset),
  // then refetches that node's own group so the Palette's disclosure list
  // picks up the new preset immediately.
  savePreset: (nodeId: number) => Promise<void>;
  // Right-click "Make Default Preset" — saves nodeId's state as the
  // fixed-name "default" preset for its kind/plugin (overwriting any
  // previous one), so every later fresh node of that kind loads from it.
  // Same refetch-that-group-on-completion shape as savePreset.
  makeDefaultPreset: (nodeId: number) => Promise<void>;
  renamePreset: (path: string, newName: string, groupKey: string, isPlugin: boolean) => Promise<void>;
  deletePreset: (path: string, groupKey: string, isPlugin: boolean) => Promise<void>;
  // Atomic node-from-preset drop (one undo step) — see bridge.addNodeFromPreset.
  // Returns the new node id, or 0 on failure (surfaced via lastError).
  addNodeFromPreset: (presetPath: string, position: { x: number; y: number }) => Promise<number>;

  // --- Group presets ---
  // Right-click "Save Group as Preset" on a Group node — see
  // bridge.saveGroupPreset. Refetches groupKey="group"'s own preset list
  // afterward so the Palette's Group disclosure picks up the new preset
  // immediately, same refetch-on-completion shape as savePreset above.
  saveGroupPreset: (nodeId: number) => Promise<void>;
  // The Palette's Group entry's own preset rows, dropped onto the canvas —
  // see bridge.addGroupFromPreset. Same patch-in-via-GraphDelta shape
  // groupSelection below uses. Returns the new Group's id, or 0 on failure
  // (surfaced via lastError).
  addGroupFromPreset: (presetPath: string, position: { x: number; y: number }) => Promise<number>;
}

export const createPresetsSlice = (set: StoreSet, get: StoreGet): PresetsSlice => ({
  presetsByGroupKey: {},
  fetchPresets: async (groupKey, isPlugin) => {
    const presets = await bridge.listPresets(groupKey, isPlugin);
    const cacheKey = `${isPlugin ? "plugin" : "kind"}:${groupKey}`;
    set((s) => ({ presetsByGroupKey: { ...s.presetsByGroupKey, [cacheKey]: presets } }));
  },

  savePreset: async (nodeId) => {
    const result = await bridge.savePreset(nodeId);
    if (!result.ok) {
      set({ lastError: result.error || "Failed to save preset." });
      return;
    }
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    if (!node) return;
    const isPlugin = node.data.kind === "plugin";
    const groupKey = isPlugin ? node.data.pluginIdentifier ?? "" : node.data.kind;
    await get().fetchPresets(groupKey, isPlugin);
  },

  makeDefaultPreset: async (nodeId) => {
    const result = await bridge.makeDefaultPreset(nodeId);
    if (!result.ok) {
      set({ lastError: result.error || "Failed to make default preset." });
      return;
    }
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    if (!node) return;
    const isPlugin = node.data.kind === "plugin";
    const groupKey = isPlugin ? node.data.pluginIdentifier ?? "" : node.data.kind;
    await get().fetchPresets(groupKey, isPlugin);
  },

  renamePreset: async (path, newName, groupKey, isPlugin) => {
    await bridge.renamePreset(path, newName);
    await get().fetchPresets(groupKey, isPlugin);
  },

  deletePreset: async (path, groupKey, isPlugin) => {
    await bridge.deletePreset(path);
    await get().fetchPresets(groupKey, isPlugin);
  },

  addNodeFromPreset: async (presetPath, position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const delta = await bridge.addNodeFromPreset(presetPath, position.x, position.y, parentGroupId);
    if (!delta || typeof delta === "number" || !delta.newNodeId) {
      set({ lastError: "Failed to load preset — its plugin may no longer be installed." });
      return 0;
    }
    // Patched in via the delta, same as addNodeAt, not a full refresh().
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

  saveGroupPreset: async (nodeId) => {
    const result = await bridge.saveGroupPreset(nodeId);
    if (!result.ok) {
      set({ lastError: result.error || "Failed to save group preset." });
      return;
    }
    await get().fetchPresets("group", false);
  },

  addGroupFromPreset: async (presetPath, position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const result = await bridge.addGroupFromPreset(presetPath, position.x, position.y, parentGroupId);
    if (!result) {
      set({ lastError: "Failed to load group preset — it may be missing or corrupt." });
      return 0;
    }
    // Same patch-in-via-GraphDelta shape groupSelection() below uses.
    const { nodes, edges } = get();
    const patched = applyGraphDelta(result, nodes, edges);
    const groupIdString = String(result.groupId);
    set({
      nodes: applySelection(patched.nodes, (n) => n.id === groupIdString),
      edges: patched.edges,
      canUndo: result.canUndo,
      canRedo: result.canRedo,
      tempo: result.tempo,
      isPlaying: result.isPlaying,
    });
    return result.groupId;
  },
});
