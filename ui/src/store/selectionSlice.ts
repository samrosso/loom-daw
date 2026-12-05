// Selection, clipboard, duplicate and dissolve.

import * as bridge from "@/bridge";
import { applySelection, findDissolvePair, applyGraphDelta } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface SelectionSlice {
  // See docs/agents/architecture.md §4, duplicateNode.
  clipboard: number[]; // node ids, re-read at paste.
  pasteCount: number; // staircases pastes.
  // One undo step, keeping internal edges. Selects the copies.
  duplicateNodes: (ids: number[], offset: { x: number; y: number }) => Promise<void>;
  copySelection: () => void;
  pasteClipboard: (at?: { x: number; y: number }) => Promise<void>;
  selectAll: () => void;
  deselectAll: () => void;
  // Ctrl+X: deletes a node, bridging one input to one output.
  dissolveNode: (nodeId: number) => Promise<void>;
  canDissolve: (nodeId: number) => boolean;
}

export const createSelectionSlice = (set: StoreSet, get: StoreGet): SelectionSlice => ({
  clipboard: [],
  pasteCount: 0,
  duplicateNodes: async (ids, offset) => {
    const result = await bridge.duplicateNodes(ids, offset.x, offset.y);
    if (!result || result.newNodeIds.length === 0) {
      set({ lastError: "Failed to duplicate — the source node may have been removed." });
      return;
    }
    // Patch via delta, not refresh().
    const { nodes, edges } = get();
    const patched = applyGraphDelta(result, nodes, edges);
    const newIdStrings = new Set(result.newNodeIds.map(String));
    set({
      nodes: applySelection(patched.nodes, (n) => newIdStrings.has(n.id)),
      edges: patched.edges,
      canUndo: result.canUndo,
      canRedo: result.canRedo,
      tempo: result.tempo,
      isPlaying: result.isPlaying,
    });
  },

  copySelection: () => {
    const ids = get().nodes.filter((n) => n.selected).map((n) => Number(n.id));
    set({ clipboard: ids, pasteCount: 0 });
  },

  pasteClipboard: async (at) => {
    const { clipboard, nodes, pasteCount } = get();
    if (clipboard.length === 0) return;

    let offset: { x: number; y: number };
    if (at) {
      const first = nodes.find((n) => Number(n.id) === clipboard[0]);
      offset = first
        ? { x: at.x - first.position.x, y: at.y - first.position.y }
        : { x: 24, y: 24 };
    } else {
      const step = 24 * (pasteCount + 1);
      offset = { x: step, y: step };
    }

    await get().duplicateNodes(clipboard, offset);
    set({ pasteCount: pasteCount + 1 });
  },

  selectAll: () => {
    set((s) => ({ nodes: applySelection(s.nodes, () => true) }));
  },

  deselectAll: () => {
    set((s) => ({ nodes: applySelection(s.nodes, () => false) }));
  },

  canDissolve: (nodeId) => {
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    if (node?.data.frozenBy !== undefined) return false;   // frozen nodes are locked
    return !!findDissolvePair(get().nodes, get().edges, nodeId);
  },

  dissolveNode: async (nodeId) => {
    const { nodes, edges } = get();
    if (nodes.find((n) => Number(n.id) === nodeId)?.data.frozenBy !== undefined) {
      set({ lastError: "Can't dissolve a frozen node. Unfreeze it first." });
      return;
    }
    const pair = findDissolvePair(nodes, edges, nodeId);
    if (!pair) {
      set({ lastError: "Can't dissolve — no compatible input/output wire pair." });
      return;
    }
    const { inEdge, outEdge } = pair;

    // One call, one undo step.
    const delta = await bridge.dissolveNode(
      nodeId,
      Number(inEdge.source),
      Number(inEdge.sourceHandle),
      Number(outEdge.target),
      Number(outEdge.targetHandle),
    );
    if (!delta) {
      set({ lastError: "Can't dissolve — incompatible port kinds on either side." });
      return;
    }
    const patched = applyGraphDelta(delta, get().nodes, get().edges);
    set({
      nodes: patched.nodes,
      edges: patched.edges,
      canUndo: delta.canUndo,
      canRedo: delta.canRedo,
      tempo: delta.tempo,
      isPlaying: delta.isPlaying,
    });
  },
});
