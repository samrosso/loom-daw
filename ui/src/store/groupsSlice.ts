// Node grouping: the group view stack, creating and dissolving groups,
// and Group Input/Output ports.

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
  // Node grouping: which group's contents the canvas currently shows — the
  // chain of Group node ids entered so far, top = current scope (empty =
  // project root). Frontend-only view state, never touched by refresh()'s
  // wholesale replace, same category as spliceCandidateEdgeId above —
  // "which group am I looking at" is not part of GraphState, since C++ has
  // no concept of a "current view," only a flat node/edge list scoped by
  // each node's own parentGroupId. See Canvas.tsx's visibleNodes/
  // visibleEdges derivation.
  groupViewStack: number[];

  // --- Node grouping ---
  // Pushes onto groupViewStack — the group node's "Enter ▸" button.
  enterGroup: (groupId: number) => void;
  // Truncates groupViewStack to `depth` entries — the breadcrumb bar's
  // click target (exitToDepth(0) = back to root).
  exitToDepth: (depth: number) => void;

  // The Palette's new "Group" entry, dragged as an empty row (no preset
  // path) — creates a brand-new empty Group at `position` and selects it,
  // same patch-in-via-GraphDelta shape groupSelection below uses. Returns
  // the new Group's id (createEmptyGroup always succeeds — there's no
  // member list to reject — so unlike addNodeAt this never actually
  // returns 0 in practice, but keeps the same Promise<number> shape for a
  // uniform call site in Canvas.tsx's handleDrop).
  createEmptyGroup: (position: { x: number; y: number }) => Promise<number>;
  // Collapses the given node ids into a new Group (auto-creating its Group
  // Input/Output), selects the new Group node, and stays at the current
  // scope — mirrors duplicateNodes' "don't auto-navigate" precedent.
  groupSelection: (ids: number[], name?: string) => Promise<void>;
  // Promotes an existing Group's members and removes it — the context
  // menu's "Ungroup" action. Pops groupViewStack if it currently names
  // `groupId`, since that scope no longer exists.
  ungroupSelection: (groupId: number) => Promise<void>;
  renameGroup: (groupId: number, name: string) => Promise<void>;
  addGroupPort: (ioNodeId: number, kind: PortKind, name: string) => Promise<void>;
  removeGroupPort: (ioNodeId: number, portId: number) => Promise<void>;
  renameGroupPort: (ioNodeId: number, portId: number, name: string) => Promise<void>;
}

export const createGroupsSlice = (set: StoreSet, get: StoreGet): GroupsSlice => ({
  groupViewStack: [],
  enterGroup: (groupId) => {
    // Clears selection on navigation — a node selected in one scope isn't
    // rendered in another, and leaving its `selected` flag set would let a
    // stray cross-scope selection silently leak into a later action
    // (Ctrl+D/Ctrl+C/Ctrl+G) run from the new scope.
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
    // Patches the delta in rather than a full refresh() — see GraphDelta's
    // own comment in types.ts. Covers the new Group + its Group Input/
    // Output, the rewired boundary edges, and every member's own
    // parentGroupId reparenting.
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
    // A group that itself exposes params to an outer group drops those
    // mirror knobs; the delta's updatedNodes carries every ancestor Group's
    // fresh descriptor. Only the arrangement still needs a refetch then, for
    // an automation lane that targeted a dropped mirror.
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

    // Patched in via the delta. The one change it doesn't carry: each
    // promoted member's exposedToGroup flags, which ProjectController::
    // ungroupNode clears because their mirrors lived on the removed group.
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

  // NodePatch, not refresh(): only the I/O node and its parent Group's
  // mirrored port list change, plus any wire a removal dropped.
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

  // Same port id on the I/O node and on its parent Group, see
  // ProjectController::renameGroupPort.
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
