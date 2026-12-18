// The graph: refresh, add, connect, splice, delete, undo, freeze.

import {
  applyEdgeChanges,
  applyNodeChanges,
  type Connection,
  type NodeChange,
  type EdgeChange,
} from "@xyflow/react";
import * as bridge from "@/bridge";
import type { NodeDescriptor, PaletteNodeKind } from "@/types";
import type { DragKind } from "@/Palette";
import { portKindOfPortMap } from "@/lib/edgeSplice";
import { deepEqual } from "@/lib/deepEqual";
import { snapCoord } from "./constants";
import type { LoomNode, LoomEdge, StoreSet, StoreGet } from "./storeTypes";
import {
  toFlowNode,
  sameBackendSize,
  toFlowEdge,
  applyGraphDelta,
  patchNodeDescriptor,
  withName,
} from "./flow";

// Overlapping refresh() calls can resolve out of order.
// Only the latest request id may apply its result.
let refreshRequestId = 0;

// syncState() shares that id and could drop a snapshot.
// So with a refresh in flight, it refreshes instead.
let refreshesInFlight = 0;

export interface GraphSlice {
  nodes: LoomNode[];
  edges: LoomEdge[];
  canUndo: boolean;
  canRedo: boolean;
  loaded: boolean;
  lastError: string | null;
  // Wire highlighted as a splice target. Transient UI state.
  spliceCandidateEdgeId: number | null;

  // Wire about to be removed by Shift. Transient preview.
  pendingDeleteEdgeId: number | null;

  // Snaps all nodes in this scope. One undo step.
  snapAllToGrid: () => Promise<void>;

  refresh: () => Promise<void>;
  // Fetches sync scalars only, no nodes or edges.
  syncState: () => Promise<void>;
  // Returns the new node id, or 0.
  addNodeAt: (kind: PaletteNodeKind, position: { x: number; y: number }) => Promise<number>;
  // Palette lacks a ReactFlow instance. Canvas resolves this.
  requestAddNodeAtCenter: (kind: DragKind, pluginId?: string | null) => void;
  pendingCenterAdd: { kind: DragKind; pluginId: string | null } | null;
  // Reads and clears in one step.
  consumePendingCenterAdd: () => { kind: DragKind; pluginId: string | null } | null;
  // Renames any node's label.
  renameNode: (nodeId: number, name: string) => Promise<void>;
  // `color` is hex. Null restores the default.
  setNodeColor: (nodeIds: number[], color: string | null) => Promise<void>;
  previewNodeColor: (nodeIds: number[], color: string | null) => void;
  onNodesChange: (changes: NodeChange<LoomNode>[]) => void;
  onEdgesChange: (changes: EdgeChange<LoomEdge>[]) => void;
  // `hotSwap` first removes wires on the target input.
  onConnect: (connection: Connection, hotSwap?: boolean) => Promise<void>;
  // For failures with no bridge call behind them.
  setLastError: (message: string | null) => void;
  // Persist every moved node, or others snap back.
  onNodeDragStop: (moved: { nodeId: string; position: { x: number; y: number } }[]) => Promise<void>;
  // Local setter, no bridge call.
  setSpliceCandidateEdge: (edgeId: number | null) => void;
  // Local setter, no bridge call.
  setPendingDeleteEdge: (edgeId: number | null) => void;
  // Splices a node into a wire as one undo step.
  // `moved` persists even if refused. Skip onNodeDragStop then.
  // Rejection is silent: the user never asked to connect.
  trySpliceOntoEdge: (
    nodeId: number,
    edgeId: number,
    inPort: number,
    outPort: number,
    options?: {
      moved?: { nodeId: string; position: { x: number; y: number } }[];
      joinNodeAdd?: boolean;
    }
  ) => Promise<boolean>;
  onNodesDelete: (deleted: LoomNode[]) => Promise<void>;
  onEdgesDelete: (deleted: LoomEdge[]) => Promise<void>;
  // Deletes one wire without selecting it.
  deleteEdge: (edgeId: number) => Promise<void>;

  undo: () => Promise<void>;
  redo: () => Promise<void>;
  // A refused or fully rebuilt step refreshes instead.
  applyUndoRedoReply: (reply: bridge.UndoRedoReply) => Promise<void>;

  // Plugin nodes only.
  setNodeAudioThreadOnly: (nodeIds: number[], audioThreadOnly: boolean) => Promise<void>;
  // Unfreezes a set, named by any member.
  unfreezeNode: (nodeId: number) => Promise<void>;
}

export const createGraphSlice = (set: StoreSet, get: StoreGet): GraphSlice => ({
  nodes: [],
  edges: [],
  canUndo: false,
  canRedo: false,
  loaded: false,
  lastError: null,
  spliceCandidateEdgeId: null,
  pendingDeleteEdgeId: null,
  refresh: async () => {
    const requestId = ++refreshRequestId;
    ++refreshesInFlight;
    // Any of these refreshes may change the arrangement.
    void get().fetchArrangement();
    try {
      const state = await bridge.getGraphState();
      // Carry client-only selection and size from previous nodes.
      const prevById = new Map(get().nodes.map((n) => [n.id, n]));
      // Lookup maps, so unchanged edges can be reused.
      const nodesById = new Map(state.nodes.map((n) => [n.id, n]));
      const prevNodes = get().nodes;
      const prevEdges = get().edges;
      const prevEdgeById = new Map(prevEdges.map((e) => [e.id, e]));

      // Truncate the group stack at the first missing group.
      const liveIds = new Set(state.nodes.map((d) => d.id));
      const stack = get().groupViewStack;
      const firstMissing = stack.findIndex((id) => !liveIds.has(id));
      const nextStack = firstMissing === -1 ? stack : stack.slice(0, firstMissing);

      // A newer refresh() wins.
      if (requestId !== refreshRequestId) return;

      const nextNodes = state.nodes.map((d) => {
        const idStr = String(d.id);
        const prev = prevById.get(idStr);
        // Reuse identical nodes, or React.memo is defeated.
        // That froze the UI on every edit.
        if (prev && deepEqual(prev.data, d)) return prev;

        const flowNode = toFlowNode(d);
        if (prev) {
          flowNode.selected = prev.selected;
          if (sameBackendSize(prev.data, d)) {
            if (prev.width != null) flowNode.width = prev.width;
            if (prev.height != null) flowNode.height = prev.height;
          }
        }
        return flowNode;
      });
      const nextEdges = state.edges.map((e) => {
        const idStr = String(e.id);
        const prev = prevEdgeById.get(idStr);
        if (prev && deepEqual(prev.data, e)) return prev;
        return toFlowEdge(e, nodesById);
      });

      // Return the previous array when nothing changed.
      // Many components select the whole nodes or edges array.
      const nodesUnchanged =
        nextNodes.length === prevNodes.length && nextNodes.every((n, i) => n === prevNodes[i]);
      const edgesUnchanged =
        nextEdges.length === prevEdges.length && nextEdges.every((e, i) => e === prevEdges[i]);

      set({
        nodes: nodesUnchanged ? prevNodes : nextNodes,
        edges: edgesUnchanged ? prevEdges : nextEdges,
        canUndo: state.canUndo,
        canRedo: state.canRedo,
        tempo: state.tempo,
        isPlaying: state.isPlaying,
        loaded: true,
        lastError: null,
        groupViewStack: nextStack,
      });
    } catch (error) {
      if (requestId !== refreshRequestId) return;
      set({ lastError: error instanceof Error ? error.message : String(error) });
    } finally {
      --refreshesInFlight;
    }
  },

  // For edits that already patched optimistically.
  // Skips a full getGraphState(), which froze large graphs.
  syncState: async () => {
    // Superseding a refresh would drop its snapshot.
    if (refreshesInFlight > 0) return get().refresh();
    const requestId = ++refreshRequestId;
    try {
      const state = await bridge.getSyncState();
      if (requestId !== refreshRequestId) return;
      set({
        canUndo: state.canUndo,
        canRedo: state.canRedo,
        tempo: state.tempo,
        isPlaying: state.isPlaying,
        lastError: null,
      });
    } catch (error) {
      if (requestId !== refreshRequestId) return;
      set({ lastError: error instanceof Error ? error.message : String(error) });
    }
  },

  addNodeAt: async (kind, position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const delta = await bridge.addNode(kind, position.x, position.y, parentGroupId);
    // 0 means unknown kind or bad args.
    if (!delta || typeof delta === "number") return 0;

    // Patch via delta: a refetch takes seconds.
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

  requestAddNodeAtCenter: (kind, pluginId = null) => {
    set({ pendingCenterAdd: { kind, pluginId } });
  },

  pendingCenterAdd: null,

  consumePendingCenterAdd: () => {
    const request = get().pendingCenterAdd;
    if (request !== null) set({ pendingCenterAdd: null });
    return request;
  },

  // Rename and color patch locally. See patchNodeDescriptor.
  renameNode: async (nodeId, name) => {
    set((s) => ({ nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => withName(d, name)) }));
    await bridge.renameNode(nodeId, name);
    await get().syncState();
  },

  // Local only: no bridge call, so no undo step.
  previewNodeColor: (nodeIds, color) => {
    set((s) => ({
      nodes: nodeIds.reduce(
        (nodes, id) =>
          patchNodeDescriptor(nodes, id, (d) => {
            const next: NodeDescriptor = { ...d, nodeColor: color ?? "" };
            if (!next.nodeColor) delete next.nodeColor;
            return next;
          }),
        s.nodes
      ),
    }));
  },

  setNodeColor: async (nodeIds, color) => {
    get().previewNodeColor(nodeIds, color);
    await Promise.all(nodeIds.map((id) => bridge.setNodeColor(id, color ?? "")));
    await get().syncState();
  },

  onNodesChange: (changes) => {
    set({ nodes: applyNodeChanges(changes, get().nodes) });
  },

  onEdgesChange: (changes) => {
    set({ edges: applyEdgeChanges(changes, get().edges) });
  },

  setLastError: (message) => {
    set({ lastError: message });
  },

  onConnect: async (connection, hotSwap = false) => {
    if (
      connection.source === null ||
      connection.target === null ||
      connection.sourceHandle === null ||
      connection.targetHandle === null
    )
      return;

    const removedIds = new Set<string>();
    if (hotSwap) {
      const existing = get().edges.filter(
        (e) => e.target === connection.target && e.targetHandle === connection.targetHandle
      );
      for (const e of existing) if (await bridge.disconnectEdge(Number(e.id))) removedIds.add(e.id);
      if (removedIds.size > 0) set((s) => ({ edges: s.edges.filter((e) => !removedIds.has(e.id)) }));
    }

    const edgeId = await bridge.connectEdge(
      Number(connection.source),
      Number(connection.sourceHandle),
      Number(connection.target),
      Number(connection.targetHandle)
    );

    if (!bridge.edgeConnectSucceeded(edgeId)) {
      // Each removal was one undo step.
      for (let i = 0; i < removedIds.size; ++i) await get().applyUndoRedoReply(await bridge.undo());
      set({ lastError: "Connection rejected — incompatible ports." });
      return;
    }

    // Fetch only the new edge. A refresh() froze the UI.
    // Falls back if the edge already vanished.
    const edgeState = await bridge.getEdgeState(edgeId);
    if (!edgeState) {
      await get().refresh();
      return;
    }
    const nodesById = new Map(get().nodes.map((n) => [n.data.id, n.data]));
    const newId = String(edgeId);

    // Setting: new modulation cables start unipolar.
    // Amount is 0, so flipping is silent.
    let newEdge = edgeState.edge;
    if (
      !newEdge.unipolar &&
      portKindOfPortMap(nodesById, newEdge.fromNode, newEdge.fromPort) === "control"
    ) {
      if (get().generalSettings === null) await get().fetchGeneralSettings();
      if (get().generalSettings?.defaultModulationUnipolar === true) {
        await bridge.setEdgeUnipolar(edgeId, true);
        newEdge = { ...newEdge, unipolar: true };
      }
    }
    set((s) => ({
      // A racing refresh() may have added it already.
      edges: [...s.edges.filter((e) => e.id !== newId), toFlowEdge(newEdge, nodesById)],
      canUndo: edgeState.canUndo,
      canRedo: edgeState.canRedo,
      tempo: edgeState.tempo,
      isPlaying: edgeState.isPlaying,
    }));
  },

  onNodeDragStop: async (moved) => {
    // One call, one undo step.
    await bridge.moveNodes(moved.map(({ nodeId, position }) => ({ nodeId: Number(nodeId), x: position.x, y: position.y })));
    // React Flow already holds the final positions.
    await get().syncState();
  },

  snapAllToGrid: async () => {
    // Only nodes in the current group scope.
    const { nodes, groupViewStack } = get();
    const scopeId = groupViewStack.length > 0 ? groupViewStack[groupViewStack.length - 1] : 0;
    const scoped = nodes.filter((n) => (n.data.parentGroupId || 0) === scopeId);
    const snapped = new Map(
      scoped.map((n) => [n.id, { x: snapCoord(n.position.x), y: snapCoord(n.position.y) }])
    );
    // moveNode stores exact positions, so patch locally.
    set((s) => ({
      nodes: s.nodes.map((n) => {
        const p = snapped.get(n.id);
        return p ? { ...n, position: p, data: { ...n.data, x: p.x, y: p.y } } : n;
      }),
    }));
    await bridge.moveNodes(scoped.map((n) => ({ nodeId: Number(n.id), ...snapped.get(n.id)! })));
    await get().syncState();
  },

  setSpliceCandidateEdge: (edgeId) => {
    if (get().spliceCandidateEdgeId !== edgeId) set({ spliceCandidateEdgeId: edgeId });
  },

  setPendingDeleteEdge: (edgeId) => {
    if (get().pendingDeleteEdgeId !== edgeId) set({ pendingDeleteEdgeId: edgeId });
  },

  trySpliceOntoEdge: async (nodeId, edgeId, inPort, outPort, options = {}) => {
    const moves = (options.moved ?? []).map(({ nodeId: id, position }) => ({
      nodeId: Number(id),
      x: position.x,
      y: position.y,
    }));
    const legs = await bridge.spliceNodeOntoEdge(
      nodeId,
      edgeId,
      inPort,
      outPort,
      moves,
      options.joinNodeAdd ?? false
    );
    if (!legs) {
      // A refused splice still applied the drag.
      await get().syncState();
      return false;
    }
    const { firstEdgeId: firstId, secondEdgeId: secondId } = legs;

    // Patch the two new edges, like onConnect().
    const [firstState, secondState] = await Promise.all([
      bridge.getEdgeState(firstId),
      bridge.getEdgeState(secondId),
    ]);
    if (!firstState || !secondState) {
      await get().refresh();
      return true;
    }
    const nodesById = new Map(get().nodes.map((n) => [n.data.id, n.data]));
    const replaced = new Set([String(edgeId), String(firstId), String(secondId)]);
    set((s) => ({
      edges: [
        ...s.edges.filter((e) => !replaced.has(e.id)),
        toFlowEdge(firstState.edge, nodesById),
        toFlowEdge(secondState.edge, nodesById),
      ],
      canUndo: secondState.canUndo,
      canRedo: secondState.canRedo,
      tempo: secondState.tempo,
      isPlaying: secondState.isPlaying,
    }));
    return true;
  },

  onNodesDelete: async (deleted) => {
    const delta = await bridge.removeNodes(deleted.map((n) => Number(n.id)));
    if (delta) {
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
    }
    // A deleted switch drops its lane backend-side.
    void get().fetchArrangement();
  },

  onEdgesDelete: async (deleted) => {
    const refused: string[] = [];
    for (const edge of deleted) if (!(await bridge.disconnectEdge(Number(edge.id)))) refused.push(edge.id);
    // No cascade, so filter locally. Refusals refetch.
    if (refused.length > 0) {
      await get().refresh();
      return;
    }
    const removedIds = new Set(deleted.map((e) => e.id));
    set((s) => ({ edges: s.edges.filter((e) => !removedIds.has(e.id)) }));
    await get().syncState();
  },

  deleteEdge: async (edgeId) => {
    // False: refused, keep the wire.
    if (!(await bridge.disconnectEdge(edgeId))) return;
    const idString = String(edgeId);
    set((s) => ({ edges: s.edges.filter((e) => e.id !== idString) }));
    await get().syncState();
  },

  undo: async () => {
    await get().applyUndoRedoReply(await bridge.undo());
    // Mappings sit outside undo state. Refetch them here.
    void get().fetchMidiMappings();
  },

  applyUndoRedoReply: async (reply) => {
    if (!reply || reply.full) {
      await get().refresh();
      return;
    }

    // Supersede in-flight refreshes holding the pre-undo graph.
    ++refreshRequestId;
    void get().fetchArrangement();

    const { nodes, edges, groupViewStack } = get();
    const patched = applyGraphDelta(reply, nodes, edges, true);
    // Leave an undone group scope.
    const removed = new Set(reply.removedNodeIds);
    const firstMissing = groupViewStack.findIndex((id) => removed.has(id));
    set({
      nodes: patched.nodes,
      edges: patched.edges,
      canUndo: reply.canUndo,
      canRedo: reply.canRedo,
      tempo: reply.tempo,
      isPlaying: reply.isPlaying,
      lastError: null,
      groupViewStack: firstMissing === -1 ? groupViewStack : groupViewStack.slice(0, firstMissing),
    });
  },

  redo: async () => {
    await get().applyUndoRedoReply(await bridge.redo());
    void get().fetchMidiMappings();
  },

  // Patch the flag locally, or the menu toggle sticks.
  setNodeAudioThreadOnly: async (nodeIds, audioThreadOnly) => {
    const results = await Promise.all(
      nodeIds.map((id) => bridge.setNodeAudioThreadOnly(id, audioThreadOnly))
    );
    const accepted = nodeIds.filter((_, i) => results[i]);
    set((s) => ({
      nodes: accepted.reduce(
        (nodes, id) =>
          patchNodeDescriptor(nodes, id, (d) => {
            const next: NodeDescriptor = { ...d, audioThreadOnly };
            if (!audioThreadOnly) delete next.audioThreadOnly;
            return next;
          }),
        s.nodes
      ),
    }));
    await get().syncState();
  },

  unfreezeNode: async (nodeId) => {
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    const target = node?.data.frozenBy;
    if (target === undefined) return;
    await bridge.unfreezeNode(target);
    await get().refresh();   // every member's descriptor changed
  },
});
