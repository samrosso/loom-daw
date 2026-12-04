/**
 * OverviewCanvas — the Overview panel's own React Flow instance.
 *
 * Rendered by OverviewPanel.tsx inside its own <ReactFlowProvider> — a
 * second provider instance is required because React Flow's own internal
 * state (viewport, selection, node measurements) is per-provider, and the
 * Overview must stay entirely independent of the main canvas's.
 *
 * Node list is built from the store's own `nodes` (every group scope, no
 * parentGroupId filter — flat, on purpose: reaching a node buried several
 * groups deep instantly is the whole point of this panel), keeping only
 * whichever ones carry data.inOverview, remapped onto their own
 * overviewX/overviewY position instead of the main canvas's x/y. No edges
 * are ever rendered (the Overview carries no wires of any kind), and
 * nodesConnectable is off as a backstop — every node renderer already drops
 * its own Handles via useIsOverview(), so this prop only matters if some
 * future kind forgets to.
 *
 * The right-click menu here is deliberately node-only: there is no pane
 * menu, because a pane menu would put "Add Node" and "Paste" one
 * right-click away from a canvas whose entire promise is that it cannot
 * change the graph.
 *
 * Selection is local React state (localSelection, a Set<string>), NEVER
 * written into the store's `nodes[].selected`. If it were, an Overview
 * selection would silently become a target for the main canvas's Ctrl+D /
 * Ctrl+G / Delete — see the removed spec 2026-08-28-overview-panel-design (git history)'s own "load-bearing" callout.
 * onNodesChange below only ever reacts to "select", "position", and
 * "dimensions" change types (the last kept purely local, so `measured`
 * survives the per-frame node rebuild — see nodeDimensions), and never
 * calls the store's own onNodesChange.
 */
import { useCallback, useEffect, useMemo, useRef, useState, type ComponentType } from "react";
import { Background, Controls, ReactFlow, useReactFlow, type NodeChange, type NodeProps } from "@xyflow/react";
import { CANVAS_GRID_SIZE, useGraphStore, useNodesIgnoringPosition, type LoomEdge, type LoomNode } from "@/store";
import { nodeTypes } from "@/Canvas";
import { LiveOverlayCanvas, LiveOverlayProvider } from "@/live/overlay/LiveOverlayReact";
import { useFitClip } from "@/lib/fitClip";
import { OverviewContext } from "@/OverviewContext";
import * as ContextMenu from "@/ContextMenu";
import { tokenColor } from "@/live/overlay/slotStyle";

// No edges are ever rendered here — a stable empty array (not `[]` inline
// in JSX) so it doesn't defeat React Flow's own prop-identity checks on
// every render for no reason.
const EMPTY_EDGES: LoomEdge[] = [];
// Hides React Flow's corner attribution link.
const PRO_OPTIONS = { hideAttribution: true };

// Wraps one node renderer so every control inside it sees useIsOverview()
// === true — see OverviewContext.tsx. Built once per nodeTypes entry below,
// at module scope, never inside a render: React Flow remounts every node on
// the canvas whenever the `nodeTypes` object's own identity changes, so a
// wrapper rebuilt per render would defeat memoization for the whole
// Overview canvas on every unrelated re-render.
function withOverviewContext(
  Inner: ComponentType<NodeProps<LoomNode>>
): ComponentType<NodeProps<LoomNode>> {
  function OverviewWrappedNode(props: NodeProps<LoomNode>) {
    return (
      <OverviewContext.Provider value={true}>
        <Inner {...props} />
      </OverviewContext.Provider>
    );
  }
  return OverviewWrappedNode;
}

// Built once at module scope for the same reason withOverviewContext's own
// comment gives — see Canvas.tsx's exported `nodeTypes` for the source map
// this wraps.
const overviewNodeTypes: typeof nodeTypes = Object.fromEntries(
  Object.entries(nodeTypes).map(([kind, Component]) => [
    kind,
    withOverviewContext(Component as ComponentType<NodeProps<LoomNode>>),
  ])
) as typeof nodeTypes;

// Duplicated from Canvas.tsx's own (unexported) helper rather than exporting
// it from there — a one-line DOM query with no shared state, not worth
// widening that file's public surface for.
function isTypingInInput(): boolean {
  const el = document.activeElement;
  return el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement;
}

export function OverviewCanvas() {
  const storeNodes = useNodesIgnoringPosition();
  const setOverviewNodePosition = useGraphStore((s) => s.setOverviewNodePosition);
  const setOverviewNodePositions = useGraphStore((s) => s.setOverviewNodePositions);
  const setNodeInOverview = useGraphStore((s) => s.setNodeInOverview);
  const canvasGridVisible = useGraphStore((s) => s.canvasGridVisible);
  const { screenToFlowPosition } = useReactFlow<LoomNode, LoomEdge>();

  const containerRef = useRef<HTMLDivElement>(null);
  useFitClip(containerRef);

  const [localSelection, setLocalSelection] = useState<Set<string>>(new Set());

  // Which node the right-click menu is currently open against — same
  // single-target shape Canvas.tsx's own MenuTarget uses, minus its edge and
  // pane cases (this canvas has neither).
  const [menuNodeId, setMenuNodeId] = useState<number | null>(null);

  // Live-drag position overrides, keyed by node id — applied on top of the
  // server-known overviewX/overviewY so a drag renders smoothly at 60fps
  // without a bridge round trip per frame (same reasoning the main canvas's
  // own onNodeDragStop-only-commits contract gives). Cleared once
  // setOverviewNodePosition resolves; it patches the committed value into
  // storeNodes before its bridge call, so a node id lingers here for at
  // most one round trip even on failure.
  const [dragOverrides, setDragOverrides] = useState<Record<string, { x: number; y: number }>>({});

  // Measured node sizes, keyed by node id, fed straight back into each
  // overviewNodes entry's `measured`. The main canvas gets this for free by
  // routing every change through React Flow's own `applyNodeChanges`; this
  // canvas doesn't (see this file's top comment), so a `dimensions` change
  // would otherwise be dropped and the size never round-trips. Without it,
  // every drag frame rebuilds a fresh node object with no `measured`, React
  // Flow's `adoptUserNodes` reconciler treats the node as un-measured, and
  // it renders `visibility: hidden` until re-measured — a race the node
  // loses for as long as the pointer keeps moving. A node whose size the
  // main canvas already measured (same group scope, descriptor unchanged)
  // carries `measured` through the `...n` spread and never hit this; one in
  // a different group scope, or freshly added, did.
  const [nodeDimensions, setNodeDimensions] = useState<Record<string, { width: number; height: number }>>({});

  const overviewNodes = useMemo<LoomNode[]>(
    () =>
      storeNodes
        .filter((n) => n.data.inOverview)
        .map((n) => {
          const dims = nodeDimensions[n.id] ?? n.measured;
          return {
            ...n,
            position: dragOverrides[n.id] ?? { x: n.data.overviewX ?? 0, y: n.data.overviewY ?? 0 },
            selected: localSelection.has(n.id),
            measured: dims,
          };
        }),
    [storeNodes, localSelection, dragOverrides, nodeDimensions]
  );

  const onNodesChange = useCallback((changes: NodeChange<LoomNode>[]) => {
    for (const change of changes) {
      if (change.type === "select") {
        setLocalSelection((prev) => {
          if (prev.has(change.id) === change.selected) return prev;
          const next = new Set(prev);
          if (change.selected) next.add(change.id);
          else next.delete(change.id);
          return next;
        });
      } else if (change.type === "position" && change.position) {
        const { x, y } = change.position;
        setDragOverrides((prev) => ({ ...prev, [change.id]: { x, y } }));
      } else if (change.type === "dimensions" && change.dimensions) {
        // Persisted locally (never into the store) purely so `measured`
        // survives the per-frame overviewNodes rebuild — see nodeDimensions'
        // own comment. Not forwarded anywhere else.
        const { width, height } = change.dimensions;
        setNodeDimensions((prev) => {
          const cur = prev[change.id];
          if (cur && cur.width === width && cur.height === height) return prev;
          return { ...prev, [change.id]: { width, height } };
        });
      }
      // add/remove/replace changes are still deliberately ignored — see this
      // file's own top comment on why onNodesChange here never touches the
      // store's onNodesChange.
    }
  }, []);

  const onNodeDragStop = useCallback(
    async (_event: unknown, node: LoomNode, draggedNodes?: LoomNode[]) => {
      // draggedNodes covers every node that moved as part of this gesture
      // (the whole selection, for a multi-select drag) — same contract
      // Canvas.tsx's own handleNodeDragStop relies on; node itself is
      // always included, but guard against an empty/stale array anyway.
      const moved = draggedNodes && draggedNodes.length > 0 ? draggedNodes : [node];
      await setOverviewNodePositions(moved.map((n) => ({ nodeId: Number(n.id), x: n.position.x, y: n.position.y })));
      setDragOverrides((prev) => {
        const next = { ...prev };
        for (const n of moved) delete next[n.id];
        return next;
      });
    },
    [setOverviewNodePositions]
  );

  // Adding a reference (the main canvas's "Add to Overview" context menu
  // item) only flips inOverview server-side — ProjectController has no way
  // to know where this panel's own viewport currently is, so it leaves
  // overviewX/overviewY unset (the {0,0} default — see the design doc's
  // ProjectController API section). This effect notices any such node and
  // immediately commits a real centre position for it, so a freshly-added
  // reference doesn't silently pile up at a fixed origin underneath
  // whatever's already there. `centering` guards against re-triggering a
  // second commit for the same node while its first one is still in
  // flight (this effect reruns on every storeNodes change, which happens
  // for any edit anywhere in the graph, not just Overview additions).
  const centeringRef = useRef<Set<string>>(new Set());
  useEffect(() => {
    const uncentered = storeNodes.filter(
      (n) => n.data.inOverview && n.data.overviewX == null && n.data.overviewY == null && !centeringRef.current.has(n.id)
    );
    if (uncentered.length === 0) return;

    const rect = containerRef.current?.getBoundingClientRect();
    const screenCenter = rect
      ? { x: rect.left + rect.width / 2, y: rect.top + rect.height / 2 }
      : { x: window.innerWidth / 2, y: window.innerHeight / 2 };
    const center = screenToFlowPosition(screenCenter);

    uncentered.forEach((n, i) => {
      centeringRef.current.add(n.id);
      // Offset successive ones by (24, 24) so a multi-node add doesn't
      // land every reference fully stacked on top of the others.
      void setOverviewNodePosition(Number(n.id), center.x + i * 24, center.y + i * 24).finally(() => {
        centeringRef.current.delete(n.id);
      });
    });
  }, [storeNodes, screenToFlowPosition, setOverviewNodePosition]);

  // Delete/Backspace with an Overview selection removes those references —
  // the real nodes are untouched (setNodeInOverview, not removeNode).
  // Gated on the event target actually being inside this panel so a
  // Delete/Backspace pressed anywhere else in the app doesn't also strip
  // whatever happens to still be selected in here.
  //
  // Capture phase, and the event stops here: the main canvas's React Flow
  // listens for its delete keys (Delete, Backspace, x) on the document, so a
  // Delete meant for an Overview reference also deleted whatever real nodes
  // were selected on the main canvas.
  useEffect(() => {
    function onKeyDown(e: KeyboardEvent) {
      if (e.key !== "Delete" && e.key !== "Backspace" && e.key !== "x") return;
      if (isTypingInInput()) return;
      if (!(e.target as HTMLElement | null)?.closest?.(".overview-panel")) return;
      e.stopPropagation();
      if (e.key === "x" || localSelection.size === 0) return;
      e.preventDefault();
      const ids = Array.from(localSelection, Number);
      setLocalSelection(new Set());
      void setNodeInOverview(ids, false);
    }
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, [localSelection, setNodeInOverview]);

  return (
    <ContextMenu.Root onOpenChange={(open) => !open && setMenuNodeId(null)}>
      <ContextMenu.Trigger asChild>
        <div ref={containerRef} className="overview-canvas">
          <LiveOverlayProvider name="overview">
          <ReactFlow<LoomNode, LoomEdge>
            onNodeContextMenu={(_event, node) => setMenuNodeId(Number(node.id))}
            nodes={overviewNodes}
            edges={EMPTY_EDGES}
            nodeTypes={overviewNodeTypes}
            onNodesChange={onNodesChange}
            onNodeDragStop={(event, node, draggedNodes) => void onNodeDragStop(event, node, draggedNodes ?? [])}
            nodesConnectable={false}
            deleteKeyCode={null}
            // Ctrl+drag draws a selection marquee — same rebind off React
            // Flow's own default ('Shift') the main canvas uses, kept here
            // purely for one consistent muscle-memory gesture across both
            // canvases (Shift has no competing use in the Overview, unlike the
            // main canvas's wire hot-swap drag).
            selectionKeyCode="Control"
            colorMode="dark"
            minZoom={0.1}
            fitView
            fitViewOptions={{ padding: 0.75 }}
            proOptions={PRO_OPTIONS}
          >
            {/* Grid hidden: dots go transparent, the fill stays. */}
            <Background gap={CANVAS_GRID_SIZE} color={canvasGridVisible ? tokenColor("neutral-700") : "transparent"} bgColor={tokenColor("neutral-950")} />
            <LiveOverlayCanvas />
            <Controls />
          </ReactFlow>
          </LiveOverlayProvider>
        </div>
      </ContextMenu.Trigger>
      {menuNodeId !== null && <ContextMenu.OverviewNodeMenuContent nodeId={menuNodeId} />}
    </ContextMenu.Root>
  );
}
