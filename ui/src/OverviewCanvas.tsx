/**
 * The Overview panel's own React Flow instance.
 * A second provider keeps its state independent.
 *
 * Shows data.inOverview nodes from every scope. No edges.
 * No pane menu: this canvas must never change topology.
 *
 * Selection is local state, never `nodes[].selected`.
 * Otherwise the main canvas's Ctrl+D or Delete would hit it.
 * The store's onNodesChange is never called.
 */
import { useCallback, useEffect, useMemo, useRef, useState, type ComponentType } from "react";
import { Background, Controls, ReactFlow, useReactFlow, type NodeChange, type NodeProps } from "@xyflow/react";
import { CANVAS_GRID_SIZE, useGraphStore, useNodesIgnoringPosition, type LoomEdge, type LoomNode } from "@/store";
import { nodeTypes } from "@/Canvas";
import { LiveOverlayCanvas, LiveOverlayProvider } from "@/live/overlay/LiveOverlayReact";
import { useFitClip } from "@/lib/fitClip";
import { OverviewContext } from "@/OverviewContext";
import * as ContextMenu from "@/lib/ContextMenu";
import { OverviewNodeMenuContent } from "@/CanvasMenus";
import { tokenColor } from "@/live/overlay/slotStyle";

// Stable empty array for React Flow's identity checks.
const EMPTY_EDGES: LoomEdge[] = [];
// Hides React Flow's corner attribution link.
const PRO_OPTIONS = { hideAttribution: true };

// Wraps a renderer so useIsOverview() is true.
// Module scope: new nodeTypes would remount every node.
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

// Module scope, same reason.
const overviewNodeTypes: typeof nodeTypes = Object.fromEntries(
  Object.entries(nodeTypes).map(([kind, Component]) => [
    kind,
    withOverviewContext(Component as ComponentType<NodeProps<LoomNode>>),
  ])
) as typeof nodeTypes;

// Used until the node is measured.
const OVERVIEW_FALLBACK_SIZE = { width: 240, height: 300 };
const OVERVIEW_GAP = 16;

type Box = { x: number; y: number; width?: number; height?: number };

function overlapping(a: Box, others: Box[]): Box | undefined {
  const [aw, ah] = [a.width ?? 0, a.height ?? 0];
  return others.find(
    (b) => a.x < b.x + (b.width ?? 0) + OVERVIEW_GAP && b.x < a.x + aw + OVERVIEW_GAP &&
      a.y < b.y + (b.height ?? 0) + OVERVIEW_GAP && b.y < a.y + ah + OVERVIEW_GAP
  );
}

// Copied from Canvas.tsx rather than exported.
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

  // The node under the right-click menu.
  const [menuNodeId, setMenuNodeId] = useState<number | null>(null);

  // Local drag positions, so no bridge call per frame.
  // Cleared once setOverviewNodePosition resolves.
  const [dragOverrides, setDragOverrides] = useState<Record<string, { x: number; y: number }>>({});

  // Measured sizes, fed back as `measured`.
  // This canvas skips applyNodeChanges.
  // Without it, dragged nodes turn invisible until re-measured.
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
        // Local only, never the store.
        const { width, height } = change.dimensions;
        setNodeDimensions((prev) => {
          const cur = prev[change.id];
          if (cur && cur.width === width && cur.height === height) return prev;
          return { ...prev, [change.id]: { width, height } };
        });
      }
      // add, remove and replace are deliberately ignored.
    }
  }, []);

  const onNodeDragStop = useCallback(
    async (_event: unknown, node: LoomNode, draggedNodes?: LoomNode[]) => {
      // Guard against an empty or stale draggedNodes.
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

  // The backend can't know this viewport.
  // So new references get a centre position here.
  // `centering` stops double commits while in flight.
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
    const sizeOf = (n: LoomNode) => nodeDimensions[n.id] ?? n.measured ?? OVERVIEW_FALLBACK_SIZE;
    const placed = storeNodes
      .filter((n) => n.data.inOverview && n.data.overviewX != null && n.data.overviewY != null)
      .map((n) => ({ x: n.data.overviewX ?? 0, y: n.data.overviewY ?? 0, ...sizeOf(n) }));

    uncentered.forEach((n) => {
      centeringRef.current.add(n.id);
      const size = sizeOf(n);
      const spot = { x: center.x, y: center.y, width: size.width ?? 0, height: size.height ?? 0 };
      // Slides right past each node it would cover.
      for (let hit = overlapping(spot, placed); hit; hit = overlapping(spot, placed)) {
        spot.x = hit.x + (hit.width ?? 0) + OVERVIEW_GAP;
      }
      placed.push(spot);
      void setOverviewNodePosition(Number(n.id), spot.x, spot.y).finally(() => {
        centeringRef.current.delete(n.id);
      });
    });
  }, [storeNodes, nodeDimensions, screenToFlowPosition, setOverviewNodePosition]);

  // Delete removes references, never real nodes.
  // Only for events inside this panel.
  // Capture and stop: the main canvas listens on document.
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
            // Same marquee gesture as the main canvas.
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
      {menuNodeId !== null && <OverviewNodeMenuContent nodeId={menuNodeId} />}
    </ContextMenu.Root>
  );
}
