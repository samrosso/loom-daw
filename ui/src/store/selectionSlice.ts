// Selection and clipboard: select/deselect all, copy, paste, duplicate
// and dissolving a node out of its chain.

import * as bridge from "@/bridge";
import { applySelection, findDissolvePair, applyGraphDelta } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface SelectionSlice {
  // Classic node-editor UX: duplicate/copy/paste/select-all/dissolve — see
  // docs/agents/architecture.md §4's duplicateNode entry and this file's own
  // header comment for why these all funnel through one bridge call.
  clipboard: number[]; // copied node ids — re-read fresh at paste time, not a frozen snapshot
  pasteCount: number; // increments per paste since the last copy, for a Figma-style paste staircase
  // Calls the batched bridge.duplicateNodes (one undo step for the whole
  // selection, edges between duplicated nodes preserved — see its own
  // comment) and refreshes once at the end. Selects exactly the new node
  // ids afterward (refresh()'s own selection-carry-forward has no `prev`
  // entry for a brand-new id to inherit from).
  duplicateNodes: (ids: number[], offset: { x: number; y: number }) => Promise<void>;
  copySelection: () => void;
  pasteClipboard: (at?: { x: number; y: number }) => Promise<void>;
  selectAll: () => void;
  deselectAll: () => void;
  // Delete a node but reconnect one of its input wires to one of its output
  // wires — Blender's "dissolve" (Ctrl+X). Defined whenever at least one
  // wired input and one wired output share a port kind (see
  // findDissolvePair); any other wires on the node are dropped along with
  // it. One bridge.dissolveNode call, one undo step.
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
    // Patches the delta in rather than a full refresh() — see GraphDelta's
    // own comment in types.ts for why this graph fragment (the new nodes'
    // own descriptors, plus any edge reconnected between them) is all a
    // getGraphState() walk would have told us here that we don't already
    // have locally otherwise.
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

    // One native call, one undo step (ProjectController::dissolveNode). The
    // delta covers the removed node, every wire it took with it, and the
    // bridging wire in addedEdges.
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
