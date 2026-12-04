// Node and Group presets.

import * as bridge from "@/bridge";
import type { PresetEntry } from "@/types";
import { applySelection, applyGraphDelta } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface PresetsSlice {
  // Keyed "plugin:key" or "kind:key". Fetched per disclosure.
  presetsByGroupKey: Record<string, PresetEntry[]>;

  // --- Node presets ---
  fetchPresets: (groupKey: string, isPlugin: boolean) => Promise<void>;
  // Saves a preset and refetches its group.
  savePreset: (nodeId: number) => Promise<void>;
  // Overwrites the "default" preset used by new nodes.
  makeDefaultPreset: (nodeId: number) => Promise<void>;
  renamePreset: (path: string, newName: string, groupKey: string, isPlugin: boolean) => Promise<void>;
  deletePreset: (path: string, groupKey: string, isPlugin: boolean) => Promise<void>;
  // One undo step. Returns the id, or 0.
  addNodeFromPreset: (presetPath: string, position: { x: number; y: number }) => Promise<number>;

  // --- Group presets ---
  saveGroupPreset: (nodeId: number) => Promise<void>;
  // Returns the new Group's id, or 0.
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
    // Patched via delta.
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
    // Patched via delta.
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
