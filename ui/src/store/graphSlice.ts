// The graph itself: nodes and edges, refresh/sync, adding, connecting,
// splicing, deleting, renaming, undo/redo and freeze toggles.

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

// refresh() request sequencing: getGraphState() round trips (native bridge +
// full-graph JSON serialize/parse) are slow enough on a large graph that two
// refresh() calls can genuinely overlap. Without this guard, whichever
// getGraphState() call *resolves last* wins via set(), regardless of which
// edit was issued last — an older edit's stale snapshot can silently
// overwrite a newer one, visibly rolling back the user's latest change. Every
// refresh() call captures the post-increment counter value as its own id;
// only the call whose id still matches the counter when its response lands
// is allowed to apply it.
let refreshRequestId = 0;

// How many refresh() calls are awaiting getGraphState(). syncState() shares
// refreshRequestId, so one issued mid-refresh used to discard that refresh's
// whole node/edge snapshot while only fetching four scalars itself: a knob
// release or Space during Open Project left the old graph on screen. Now a
// syncState() that finds a refresh in flight runs a full refresh() instead.
let refreshesInFlight = 0;

export interface GraphSlice {
  nodes: LoomNode[];
  edges: LoomEdge[];
  canUndo: boolean;
  canRedo: boolean;
  loaded: boolean;
  lastError: string | null;
  // "Drop node on wire" splicing (Canvas.tsx): the edge currently highlighted
  // as a live splice target while an existing node is being dragged near it,
  // or null the rest of the time. Transient UI-only state, not part of
  // GraphState and never touched by refresh() — same category as
  // ppqPosition/edgeLevels above. LevelEdge.tsx subscribes to just its own
  // id the same way it already does for edgeLevels, so a drag tick only
  // re-renders the one wire under the cursor, not the whole edge list.
  spliceCandidateEdgeId: number | null;

  // Shift+hover-to-delete preview (Canvas.tsx/LevelEdge.tsx/PortRow): the
  // edge about to be removed if the user releases here — either Shift+
  // hovering the wire itself, or Shift+hovering an already-occupied input
  // port (the same "hot-swap" target trySpliceOntoEdge/onConnect's hotSwap
  // param already replace on drop, just previewed ahead of time here).
  // Transient UI-only state, same category as spliceCandidateEdgeId above.
  pendingDeleteEdgeId: number | null;

  // One-shot "align everything now" (Ctrl+click on the magnet button) —
  // snaps every node at the current group-view scope to the grid, same
  // parentGroupId/groupViewStack filter Canvas.tsx's own visibleNodes uses,
  // reimplemented here since the store has no access to that component-local
  // derivation. One bridge.moveNodes call, so one undo step, same shape as
  // onNodeDragStop below.
  snapAllToGrid: () => Promise<void>;

  refresh: () => Promise<void>;
  // Lightweight counterpart to refresh() — canUndo/canRedo/tempo/isPlaying
  // only, no nodes/edges refetch. See its own implementation comment for
  // which edits use this instead.
  syncState: () => Promise<void>;
  // Returns the new node's id (0 on failure) — the "drop node on wire" splice
  // gesture (Canvas.tsx) needs it to measure/hit-test the just-placed node
  // a frame later; existing call sites just discard it via `void`.
  addNodeAt: (kind: PaletteNodeKind, position: { x: number; y: number }) => Promise<number>;
  // Palette double-click ("pop at the center of canvas, no cable
  // intersection"): Palette.tsx has no ReactFlow instance of its own (it
  // sits outside Canvas.tsx's ReactFlowProvider — see App.tsx), so it can't
  // compute a viewport-relative position itself. Same "set a pending
  // request, Canvas.tsx's own effect resolves it" indirection
  // pendingRevealNodeId/consumePendingReveal already use for the same
  // reason (setCenter is likewise only reachable from Canvas.tsx's own
  // provider instance).
  requestAddNodeAtCenter: (kind: DragKind, pluginId?: string | null) => void;
  pendingCenterAdd: { kind: DragKind; pluginId: string | null } | null;
  // Reads and clears pendingCenterAdd in one step — same atomic "was there
  // one, and it's gone now" contract consumePendingReveal already has.
  consumePendingCenterAdd: () => { kind: DragKind; pluginId: string | null } | null;
  // Renames any node's own display box label — double-click on the node
  // title, any node kind. General-purpose counterpart of renameGroup/
  // renameMacroNode below, which predate this and keep their own kind
  // checks for their own call sites.
  renameNode: (nodeId: number, name: string) => Promise<void>;
  // Sets/clears the background accent color for every node in `nodeIds` at
  // once — the canvas context menu's "Color" submenu, acting on the
  // right-click's whole effective selection, same contract Duplicate/
  // Delete/setNodeInOverview already give that submenu's sibling items.
  // `color` is a hex string; null clears it back to the default look.
  setNodeColor: (nodeIds: number[], color: string | null) => Promise<void>;
  onNodesChange: (changes: NodeChange<LoomNode>[]) => void;
  onEdgesChange: (changes: EdgeChange<LoomEdge>[]) => void;
  // `hotSwap` is Canvas.tsx's Shift-held-at-drop-time flag: when true, any
  // existing wire(s) already on the target input port are disconnected
  // before the new one is made, so dragging a new connection onto an
  // occupied input replaces it instead of adding a second (summed) one.
  onConnect: (connection: Connection, hotSwap?: boolean) => Promise<void>;
  // Every other lastError write happens inside the action that failed. This
  // one exists for a failure with no bridge call behind it at all —
  // Canvas.tsx's Ctrl+click auto-connect finding no compatible port to wire
  // to, which never reaches the backend and so has no action of its own.
  setLastError: (message: string | null) => void;
  // Accepts every node that moved as part of the drag gesture (a multi-
  // selection drag moves all selected nodes together, not just the one the
  // pointer is over) so each gets its position persisted — otherwise the
  // trailing refresh() pulls the unmoved ones back from the backend and
  // they visibly snap back to their pre-drag position.
  onNodeDragStop: (moved: { nodeId: string; position: { x: number; y: number } }[]) => Promise<void>;
  // "Drop node on wire" splicing (Canvas.tsx) — sets/clears the live drag
  // highlight; a plain local setter, no bridge call.
  setSpliceCandidateEdge: (edgeId: number | null) => void;
  // Shift+hover-to-delete preview — sets/clears pendingDeleteEdgeId; a plain
  // local setter, no bridge call, same shape as setSpliceCandidateEdge.
  setPendingDeleteEdge: (edgeId: number | null) => void;
  // Replaces edgeId with source->nodeId->target as one undo step, through
  // bridge.spliceNodeOntoEdge. `moved` is the drag that led here, folded into
  // that step and persisted even if the splice is refused. So a node drag
  // onto a wire calls this INSTEAD of onNodeDragStop. `joinNodeAdd` joins the
  // addNode undo step of a node this same drop just created. Returns
  // whether it actually spliced; a rejection is silent (no lastError) since
  // the caller never explicitly asked to connect anything — it's inferred
  // from where a node was dropped/dragged.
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
  // Fast single-wire delete (LevelEdge.tsx's hover "×" button, and the
  // edge context menu's "Delete Wire") — doesn't require selecting the edge
  // first the way deleteKeyCode/onEdgesDelete above do.
  deleteEdge: (edgeId: number) => Promise<void>;

  undo: () => Promise<void>;
  redo: () => Promise<void>;
  // Patches in an undo/redo's GraphDelta instead of refetching the whole
  // graph. A refused step, or one the backend rebuilt in full, refreshes.
  applyUndoRedoReply: (reply: bridge.UndoRedoReply) => Promise<void>;

  // Parallel graph render: plugin nodes only; the backend ignores others.
  setNodeAudioThreadOnly: (nodeIds: number[], audioThreadOnly: boolean) => Promise<void>;
  // Subgraph freeze. Freezing goes through FreezeDialog.tsx, which owns the
  // render's progress; this undoes one set, named by any of its members.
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
    // Arrangement panel: load, undo, redo, New Project and node deletion all
    // end in a refresh, and each can change the arrangement backend-side.
    void get().fetchArrangement();
    try {
      const state = await bridge.getGraphState();
      // toFlowNode has no way to know a node's *client-side-only* UI state
      // (canvas selection, a manual NodeResizer resize) — replacing `nodes`
      // wholesale from scratch on every refresh silently dropped both,
      // which is what made every piano-roll note edit (each one triggers a
      // refresh) visibly deselect the node and, once resizing existed,
      // would have snapped it back to its default size. Carry those two
      // fields forward from the previous node list instead.
      const prevById = new Map(get().nodes.map((n) => [n.id, n]));
      // Same reuse idea, applied to edges below: a NodeId -> NodeDescriptor
      // map (built once) so toFlowEdge's port-kind lookup doesn't rescan the
      // full node list per edge, plus a prior-edge-by-id map so an edge
      // whose descriptor came back byte-identical can be reused wholesale
      // instead of rebuilt — same LevelEdge.tsx React.memo rationale as the
      // node path above, just for edges.
      const nodesById = new Map(state.nodes.map((n) => [n.id, n]));
      const prevNodes = get().nodes;
      const prevEdges = get().edges;
      const prevEdgeById = new Map(prevEdges.map((e) => [e.id, e]));

      // Node grouping: if an undo/redo removed a group the user is
      // currently "inside" (groupViewStack names it), truncate the stack
      // at the first entry that no longer exists rather than leaving the
      // canvas showing an orphaned scope — see groupViewStack's own comment.
      const liveIds = new Set(state.nodes.map((d) => d.id));
      const stack = get().groupViewStack;
      const firstMissing = stack.findIndex((id) => !liveIds.has(id));
      const nextStack = firstMissing === -1 ? stack : stack.slice(0, firstMissing);

      // Bail without applying if a newer refresh() has been issued since
      // this one started — its response (whenever it lands) is the one
      // that should win, not necessarily whichever resolves first.
      if (requestId !== refreshRequestId) return;

      const nextNodes = state.nodes.map((d) => {
        const idStr = String(d.id);
        const prev = prevById.get(idStr);
        // Reuse the previous node object wholesale when its descriptor came
        // back byte-identical. refresh() runs after nearly every mutating
        // action — a single knob commit included — and every node kind's
        // component is wrapped in React.memo keyed on prop identity; without
        // this, constructing a fresh `data` object for every node on every
        // refresh (regardless of whether that node changed) defeated that
        // memo for the whole canvas, forcing every node — including the
        // heavier visualizer-bearing ones (Filter's response curve,
        // Sampler's ADSR curve, Delay's echo pattern, etc.) — to re-render
        // synchronously on every single edit. That's what made the UI feel
        // like it froze on a click/param-change but stayed fluid while just
        // panning/zooming (which never calls refresh() at all).
        if (prev && JSON.stringify(prev.data) === JSON.stringify(d)) return prev;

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
        if (prev && JSON.stringify(prev.data) === JSON.stringify(e)) return prev;
        return toFlowEdge(e, nodesById);
      });

      // Per-element reuse above still leaves `.map()`'s own fresh array
      // wrapper, which breaks reference equality for anything selecting the
      // whole `nodes`/`edges` array (DeviceNode.tsx's ParamKnob and several
      // bespoke node renderers do exactly this for their own edge lookups,
      // by design — see ParamKnob's own comment on `allEdges` — specifically
      // so they DON'T re-render on a refresh() that doesn't actually touch
      // topology). When every element above came back reused in the same
      // order, hand back the previous array itself instead of the new
      // wrapper, so a refresh() that changes nothing about nodes/edges
      // (the common case for an edit on one unrelated node/param) doesn't
      // force every other node on the canvas to re-render just to discover
      // that nothing about its own edges changed.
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

  // Stop refetching the whole graph per edit: a handful of actions already
  // apply a complete, correct optimistic patch to `nodes`/`edges` themselves
  // (setParamValue's own value already landed via setParamValueLive; setEdgeAmount's
  // via setEdgeAmountLive; setSequencerSteps/setPianoRollNotes/
  // setMidiSwitchState patch the one node they touch directly) before their
  // bridge call — for those, the trailing refresh() was doing a full
  // getGraphState() (backend: walk + serialize every node/edge; frontend:
  // parse + re-diff every node/edge) purely to re-confirm canUndo/canRedo,
  // which is what made a single sequencer-step click or knob release feel
  // like it froze the UI on a large graph. syncState() fetches just those
  // four scalars via getSyncState() instead, sharing refreshRequestId with
  // refresh() so the two guard each other exactly like two overlapping
  // refresh() calls would (whichever was issued most recently wins).
  syncState: async () => {
    // Superseding an in-flight refresh() would drop its graph snapshot; a
    // fresh refresh() supersedes it with one taken after this edit instead.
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
    // Bare 0 (falsy) on unknown kind / bad args — nothing to patch.
    if (!delta || typeof delta === "number") return 0;

    // Patch the one new node in via the delta rather than a full
    // getGraphState() refetch (seconds of frozen UI on a heavy-plugin
    // graph) — same applyGraphDelta path onNodesDelete/duplicateNodes use.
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

  // Rename/color: optimistic local patch, then syncState(), not refresh().
  // See patchNodeDescriptor's comment for why.
  renameNode: async (nodeId, name) => {
    set((s) => ({ nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => withName(d, name)) }));
    await bridge.renameNode(nodeId, name);
    await get().syncState();
  },

  setNodeColor: async (nodeIds, color) => {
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

    if (hotSwap) {
      const existing = get().edges.filter(
        (e) => e.target === connection.target && e.targetHandle === connection.targetHandle
      );
      for (const e of existing) await bridge.disconnectEdge(Number(e.id));
      if (existing.length > 0) {
        const removedIds = new Set(existing.map((e) => e.id));
        set((s) => ({ edges: s.edges.filter((e) => !removedIds.has(e.id)) }));
      }
    }

    const edgeId = await bridge.connectEdge(
      Number(connection.source),
      Number(connection.sourceHandle),
      Number(connection.target),
      Number(connection.targetHandle)
    );

    if (!bridge.edgeConnectSucceeded(edgeId)) {
      set({ lastError: "Connection rejected — incompatible ports." });
      return;
    }

    // Patch just the new edge in rather than a full refresh() — on a graph
    // with a few heavy PluginInstance nodes (thousands of exposed params
    // each), getGraphState()'s full nodes walk is what made "wire two nodes
    // together" freeze the UI (see GraphBridge::handleGetEdgeState's own
    // comment). Falls back to a full refresh() if the edge has already
    // vanished by the time this resolves — shouldn't happen given nothing
    // else runs between the two calls, but don't silently drop the edge if
    // it ever does.
    const edgeState = await bridge.getEdgeState(edgeId);
    if (!edgeState) {
      await get().refresh();
      return;
    }
    const nodesById = new Map(get().nodes.map((n) => [n.data.id, n.data]));
    const newId = String(edgeId);

    // Settings > General: start new modulation cables unipolar. Only a
    // Control source qualifies, and the edge starts inert (amount 0), so
    // flipping it right away is silent.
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
      // A refresh() landing between connectEdge and getEdgeState already
      // brought this edge in; appending it again duplicated the id.
      edges: [...s.edges.filter((e) => e.id !== newId), toFlowEdge(newEdge, nodesById)],
      canUndo: edgeState.canUndo,
      canRedo: edgeState.canRedo,
      tempo: edgeState.tempo,
      isPlaying: edgeState.isPlaying,
    }));
  },

  onNodeDragStop: async (moved) => {
    // One call for the whole gesture: dragging a selection is one undo step.
    await bridge.moveNodes(moved.map(({ nodeId, position }) => ({ nodeId: Number(nodeId), x: position.x, y: position.y })));
    // syncState(), not refresh(): React Flow already applied every moved
    // node's final position to local state itself (onNodesChange during the
    // drag) before onNodeDragStop even fires, and moveNode's own backend
    // side (ProjectController::moveNode) does nothing beyond storing exactly
    // that x/y — no snapping/clamping that could disagree with it. So a full
    // getGraphState() refetch here was buying nothing but canUndo/canRedo,
    // at the same "walk every node's params" cost that made dragging a node
    // around a graph with a few heavy PluginInstance nodes freeze the UI.
    await get().syncState();
  },

  snapAllToGrid: async () => {
    // Same parentGroupId/groupViewStack scoping as Canvas.tsx's visibleNodes
    // — only the nodes at the currently-navigated-into group level move.
    const { nodes, groupViewStack } = get();
    const scopeId = groupViewStack.length > 0 ? groupViewStack[groupViewStack.length - 1] : 0;
    const scoped = nodes.filter((n) => (n.data.parentGroupId || 0) === scopeId);
    const snapped = new Map(
      scoped.map((n) => [n.id, { x: snapCoord(n.position.x), y: snapCoord(n.position.y) }])
    );
    // Patch locally, then syncState(), not refresh(): moveNode stores exactly
    // the x/y it's given (see onNodeDragStop's comment), so the snapped
    // positions computed here already are the backend's result.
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
      // A refused splice still applied the drag, so canUndo may have changed.
      await get().syncState();
      return false;
    }
    const { firstEdgeId: firstId, secondEdgeId: secondId } = legs;

    // Same rationale as onConnect() — patch the two new edges in via
    // getEdgeState rather than a full refresh(). Falls back to refresh() if
    // either has already vanished by the time this resolves — shouldn't
    // happen given nothing else runs in between, but don't silently drop an
    // edge if it ever does.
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
    // Sequential, not Promise.all: removeNode's Group branch cascades
    // (everything inside the group is deleted with it, nested groups
    // included — see GraphBridge::handleRemoveNode's own comment), so
    // each call's delta
    // must be diffed and applied against the graph state the previous call
    // in this same batch already left behind, not the state from before
    // the whole batch started.
    for (const node of deleted) {
      const delta = await bridge.removeNode(Number(node.id));
      if (!delta) continue;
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
    // A deleted switch drops its arrangement lane backend-side.
    void get().fetchArrangement();
  },

  onEdgesDelete: async (deleted) => {
    const refused: string[] = [];
    for (const edge of deleted) if (!(await bridge.disconnectEdge(Number(edge.id)))) refused.push(edge.id);
    // syncState(), not refresh(): disconnectEdge is a plain single-edge
    // removal with no cascade (GraphModel::disconnect), and the ids being
    // removed are already known locally, so there's nothing a full
    // getGraphState() walk would tell us that filtering locally doesn't.
    // A refused one (a frozen set's wire) may already be gone locally, so
    // that case refetches instead.
    if (refused.length > 0) {
      await get().refresh();
      return;
    }
    const removedIds = new Set(deleted.map((e) => e.id));
    set((s) => ({ edges: s.edges.filter((e) => !removedIds.has(e.id)) }));
    await get().syncState();
  },

  deleteEdge: async (edgeId) => {
    // Same rationale as onEdgesDelete above. False: refused, keep the wire.
    if (!(await bridge.disconnectEdge(edgeId))) return;
    const idString = String(edgeId);
    set((s) => ({ edges: s.edges.filter((e) => e.id !== idString) }));
    await get().syncState();
  },

  undo: async () => {
    await get().applyUndoRedoReply(await bridge.undo());
    // M-MIDI.6/M-MIDI.7: MidiMappingManager isn't part of ProjectState's
    // undo/redo (it's rehydrated backend-side from ProjectController::
    // loadPersistedMidiMappings — see MainComponent::
    // resyncMidiMappingsFromProjectState), so the frontend's own
    // midiMappings slice needs an explicit refetch too, same as refresh()
    // needs one for nodes/edges. Not folded into refresh() itself, which
    // runs after nearly every mutating action (a single knob commit
    // included) — mappings only ever change here, on load/newProject, or
    // at a learn-session transition (already covered).
    void get().fetchMidiMappings();
  },

  applyUndoRedoReply: async (reply) => {
    if (!reply || reply.full) {
      await get().refresh();
      return;
    }

    // Supersedes any refresh() still in flight: it was issued before this
    // step and would land the pre-undo graph over it.
    ++refreshRequestId;
    void get().fetchArrangement();

    const { nodes, edges, groupViewStack } = get();
    const patched = applyGraphDelta(reply, nodes, edges, true);
    // An undone Group the user is inside: leave its scope, as refresh() does.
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

  // Patches each accepted node's flag locally, then syncState(), not
  // refresh(): only one flag changes. Without the local patch the context
  // menu kept reading the old flag, so its toggle never flipped back.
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
