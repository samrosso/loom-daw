// Group view stack, grouping, ungrouping and Group IO ports.

import * as bridge from "@/bridge";
import type { NodeDescriptor, PortKind } from "@/types";
import {
  applySelection,
  applyGraphDelta,
  patchNodeDescriptor,
  nodePatchState,
  withName,
  renamePorts,
} from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface GroupsSlice {
  // Entered Group ids, top is current. Frontend-only view state.
  groupViewStack: number[];

  // --- Node grouping ---
  enterGroup: (groupId: number) => void;
  // exitToDepth(0) returns to root.
  exitToDepth: (depth: number) => void;

  // Creates an empty Group and selects it.
  createEmptyGroup: (position: { x: number; y: number }) => Promise<number>;
  // Collapses nodes into a Group without entering it.
  groupSelection: (ids: number[], name?: string) => Promise<void>;
  // Promotes members and removes the Group.
  ungroupSelection: (groupId: number) => Promise<void>;
  renameGroup: (groupId: number, name: string) => Promise<void>;
  addGroupPort: (ioNodeId: number, kind: PortKind, name: string) => Promise<void>;
  removeGroupPort: (ioNodeId: number, portId: number) => Promise<void>;
  renameGroupPort: (ioNodeId: number, portId: number, name: string) => Promise<void>;
}

export const createGroupsSlice = (set: StoreSet, get: StoreGet): GroupsSlice => ({
  groupViewStack: [],
  enterGroup: (groupId) => {
    // Clear selection, or it leaks across scopes.
    set((s) => ({
      groupViewStack: [...s.groupViewStack, groupId],
      nodes: applySelection(s.nodes, () => false),
    }));
  },

  exitToDepth: (depth) => {
    set((s) => ({
      groupViewStack: s.groupViewStack.slice(0, depth),
      nodes: applySelection(s.nodes, () => false),
    }));
  },

  createEmptyGroup: async (position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const result = await bridge.createEmptyGroup(position.x, position.y, parentGroupId);
    if (!result) {
      set({ lastError: "Failed to create an empty group." });
      return 0;
    }
    // Patch in via delta.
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

  groupSelection: async (ids, name) => {
    if (ids.length < 2) {
      set({ lastError: "Select at least two nodes to group." });
      return;
    }
    const result = await bridge.createGroup(ids, name ?? "Group");
    if (!result) {
      set({ lastError: "Failed to group the selected nodes." });
      return;
    }
    // Patch in via delta, not refresh().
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
  },

  ungroupSelection: async (groupId) => {
    // Outer mirrors may drop. Their automation lanes need refetching.
    const groupData = get().nodes.find((n) => n.id === String(groupId))?.data;
    const droppedMirrors = groupData?.params.some((p) => p.exposedToGroup) ?? true;

    const delta = await bridge.ungroupNode(groupId);
    if (!delta) {
      set({ lastError: "Failed to ungroup." });
      return;
    }
    if (get().groupViewStack.includes(groupId)) {
      const idx = get().groupViewStack.indexOf(groupId);
      set((s) => ({ groupViewStack: s.groupViewStack.slice(0, idx) }));
    }
    if (droppedMirrors) void get().fetchArrangement();

    // The delta omits members' cleared exposedToGroup flags.
    const { nodes, edges } = get();
    const patched = applyGraphDelta(delta, nodes, edges);
    const promoted = new Set(delta.reparented.map((r) => String(r.id)));
    set({
      nodes: patched.nodes.map((n) =>
        promoted.has(n.id) && n.data.params.some((p) => p.exposedToGroup)
          ? {
              ...n,
              data: {
                ...n.data,
                params: n.data.params.map((p) => (p.exposedToGroup ? { ...p, exposedToGroup: false } : p)),
              },
            }
          : n
      ),
      edges: patched.edges,
      canUndo: delta.canUndo,
      canRedo: delta.canRedo,
      tempo: delta.tempo,
      isPlaying: delta.isPlaying,
    });
  },

  renameGroup: async (groupId, name) => {
    set((s) => ({ nodes: patchNodeDescriptor(s.nodes, groupId, (d) => withName(d, name)) }));
    await bridge.renameGroup(groupId, name);
    await get().syncState();
  },

  // NodePatch: I/O node, parent Group and dropped wires.
  addGroupPort: async (ioNodeId, kind, name) => {
    const patch = await bridge.addGroupPort(ioNodeId, kind, name);
    if (!patch) {
      set({ lastError: "Failed to add the port." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeGroupPort: async (ioNodeId, portId) => {
    const patch = await bridge.removeGroupPort(ioNodeId, portId);
    if (!patch) {
      await get().syncState();
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  // Same port id on I/O node and Group.
  renameGroupPort: async (ioNodeId, portId, name) => {
    set((s) => {
      const io = s.nodes.find((n) => n.id === String(ioNodeId));
      const renamePort = (d: NodeDescriptor) => ({
        ...d,
        ports: renamePorts(d.ports, (p) => p.id === portId, () => name),
      });
      let nodes = patchNodeDescriptor(s.nodes, ioNodeId, renamePort);
      if (io?.data.parentGroupId) nodes = patchNodeDescriptor(nodes, io.data.parentGroupId, renamePort);
      return { nodes };
    });
    await bridge.renameGroupPort(ioNodeId, portId, name);
    await get().syncState();
  },
});
