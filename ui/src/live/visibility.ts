/**
 * Tells the backend which nodes and wires the canvas can currently see, so
 * the 30Hz tick stops serialising and scripting readouts nobody is looking at
 * (setLiveVisibility, Source/App/Bridge/LiveStateBridge.cpp).
 *
 * Mounted once, inside <ReactFlow>, as <LiveVisibility />. It watches the
 * React Flow transform and the graph store, recomputes the visible set at most
 * about four times a second (leading edge immediately, then trailing, so the
 * final resting view is always the one sent), and sends only when the set
 * actually changed.
 *
 * "Visible" is the viewport grown by half a viewport on every side, so a pan
 * does not outrun the data. The set always also holds what can be read from
 * somewhere other than the canvas rectangle:
 *   - every node in the Overview panel while it is open (any group scope)
 *   - the node whose bottom-panel editor is open
 *   - the edges on a visible Mixer, Output, Meter or BandSplitter, because
 *     those nodes draw their level meters from the wire into or out of them
 * An edge is visible when its bounding box meets the margin-grown viewport
 * even if both ends are off screen, since a long wire can cross the view.
 *
 * Framework-light on purpose: the compute is a pure function of plain inputs.
 */
import { useEffect } from "react";
import { useStoreApi } from "@xyflow/react";
import * as bridge from "@/bridge";
import { useGraphStore } from "@/store";

/** Minimum gap between two recomputes. About 4 per second. */
const MIN_INTERVAL_MS = 250;
/** The viewport is grown by this share of its own size on each side. */
const MARGIN_SHARE = 0.5;
/** Extra reach, in flow units, for a backward wire's bezier overshoot. */
const WIRE_PAD = 120;
/** Used for a node React Flow has not measured yet. */
const UNMEASURED_SIZE = 400;

/** Node kinds that read the level of the wire into or out of them. */
const EDGE_READING_KINDS: ReadonlySet<string> = new Set(["mixer", "output", "meter", "bandsplitter"]);

interface HandleRect {
  id?: string | null;
  x: number;
  y: number;
  width: number;
  height: number;
}

interface FlowNodeLike {
  measured: { width?: number; height?: number };
  internals: {
    positionAbsolute: { x: number; y: number };
    handleBounds?: { source?: HandleRect[] | null; target?: HandleRect[] | null };
  };
}

interface FlowState {
  transform: [number, number, number];
  width: number;
  height: number;
  nodeLookup: ReadonlyMap<string, FlowNodeLike>;
}

/** The slice of React Flow's store this module reads. */
interface FlowStoreLike {
  getState(): FlowState;
  subscribe(listener: () => void): () => void;
}

interface Rect {
  x0: number;
  y0: number;
  x1: number;
  y1: number;
}

export interface VisibilityInput {
  flow: FlowState;
  nodes: readonly { id: string; data: { kind: string; parentGroupId: number; inOverview?: boolean } }[];
  edges: readonly { id: string; source: string; target: string; sourceHandle?: string | null; targetHandle?: string | null }[];
  scopeId: number;
  overviewOpen: boolean;
  editorNodeId: number | null;
}

function meets(a: Rect, b: Rect): boolean {
  return a.x0 <= b.x1 && a.x1 >= b.x0 && a.y0 <= b.y1 && a.y1 >= b.y0;
}

function nodeRect(entry: FlowNodeLike): Rect {
  const { x, y } = entry.internals.positionAbsolute;
  const w = entry.measured.width ?? UNMEASURED_SIZE;
  const h = entry.measured.height ?? UNMEASURED_SIZE;
  return { x0: x, y0: y, x1: x + w, y1: y + h };
}

/** Centre of a port's handle in flow coordinates, or the node's side midpoint without one. */
function handlePoint(
  entry: FlowNodeLike,
  side: "source" | "target",
  handleId: string | null | undefined
): { x: number; y: number } {
  const { x, y } = entry.internals.positionAbsolute;
  const handle = entry.internals.handleBounds?.[side]?.find((h) => (h.id ?? null) === (handleId ?? null));
  if (handle) return { x: x + handle.x + handle.width / 2, y: y + handle.y + handle.height / 2 };
  const w = entry.measured.width ?? UNMEASURED_SIZE;
  const h = entry.measured.height ?? UNMEASURED_SIZE;
  return { x: side === "source" ? x + w : x, y: y + h / 2 };
}

/** Pure: the node and edge ids the backend should keep sending live data for. */
export function computeVisibleSet(input: VisibilityInput): { nodes: number[]; edges: number[] } {
  const { flow, nodes, edges, scopeId, overviewOpen, editorNodeId } = input;
  const [tx, ty, zoom] = flow.transform;

  const vw = flow.width / zoom;
  const vh = flow.height / zoom;
  const view: Rect = {
    x0: -tx / zoom - vw * MARGIN_SHARE,
    y0: -ty / zoom - vh * MARGIN_SHARE,
    x1: -tx / zoom + vw * (1 + MARGIN_SHARE),
    y1: -ty / zoom + vh * (1 + MARGIN_SHARE),
  };

  const visibleNodes = new Set<string>();
  const kindOf = new Map<string, string>();
  const inScope = new Set<string>();

  for (const n of nodes) {
    kindOf.set(n.id, n.data.kind);
    if ((n.data.parentGroupId || 0) !== scopeId) continue;
    inScope.add(n.id);
    const entry = flow.nodeLookup.get(n.id);
    // Not in React Flow's lookup yet (just added): keep it live rather than guess.
    if (entry === undefined || meets(nodeRect(entry), view)) visibleNodes.add(n.id);
  }

  if (overviewOpen) {
    for (const n of nodes) if (n.data.inOverview) visibleNodes.add(n.id);
  }
  if (editorNodeId !== null) visibleNodes.add(String(editorNodeId));

  const visibleEdges = new Set<string>();
  for (const e of edges) {
    // A wire on a node that draws a meter from it, wherever its other end is.
    if (
      (visibleNodes.has(e.source) && EDGE_READING_KINDS.has(kindOf.get(e.source) ?? "")) ||
      (visibleNodes.has(e.target) && EDGE_READING_KINDS.has(kindOf.get(e.target) ?? ""))
    ) {
      visibleEdges.add(e.id);
      continue;
    }
    if (!inScope.has(e.source) || !inScope.has(e.target)) continue;
    const from = flow.nodeLookup.get(e.source);
    const to = flow.nodeLookup.get(e.target);
    if (from === undefined || to === undefined) {
      visibleEdges.add(e.id);
      continue;
    }
    const a = handlePoint(from, "source", e.sourceHandle);
    const b = handlePoint(to, "target", e.targetHandle);
    const box: Rect = {
      x0: Math.min(a.x, b.x) - WIRE_PAD,
      y0: Math.min(a.y, b.y) - WIRE_PAD,
      x1: Math.max(a.x, b.x) + WIRE_PAD,
      y1: Math.max(a.y, b.y) + WIRE_PAD,
    };
    if (meets(box, view)) visibleEdges.add(e.id);
  }

  return {
    nodes: Array.from(visibleNodes, Number).sort((p, q) => p - q),
    edges: Array.from(visibleEdges, Number).sort((p, q) => p - q),
  };
}

/** Renders nothing. Reports the visible set to the backend for as long as it is mounted. */
export function LiveVisibility(): null {
  const flowStore = useStoreApi() as unknown as FlowStoreLike;

  useEffect(() => {
    if (!bridge.isNativeHost()) return;

    let timer = 0;
    let lastRunMs = 0;
    let lastKey = "";
    let disposed = false;

    const run = () => {
      timer = 0;
      lastRunMs = performance.now();
      const flow = flowStore.getState();
      // Not laid out yet: say nothing, the backend keeps sending everything.
      if (flow.width <= 0 || flow.height <= 0) return;

      const g = useGraphStore.getState();
      const scopeId = g.groupViewStack.length > 0 ? g.groupViewStack[g.groupViewStack.length - 1] : 0;
      const set = computeVisibleSet({
        flow,
        nodes: g.nodes,
        edges: g.edges,
        scopeId,
        overviewOpen: g.dockTab === "overview",
        editorNodeId: g.openEditor && g.dockTab === "editor" ? g.openEditor.nodeId : null,
      });

      const key = `${set.nodes.join(",")}|${set.edges.join(",")}`;
      if (key === lastKey) return;
      lastKey = key;
      bridge.setLiveVisibility(set).catch(() => {
        // Let the next change retry rather than believing it was delivered.
        lastKey = "";
      });
    };

    // Leading edge runs at once, later ones are spaced out, and whichever
    // notification arrives during the wait is served by the one timer, which
    // reads the state at the moment it fires: that is the trailing send.
    const schedule = () => {
      if (disposed || timer !== 0) return;
      timer = window.setTimeout(run, Math.max(0, lastRunMs + MIN_INTERVAL_MS - performance.now()));
    };

    const unsubFlow = flowStore.subscribe(schedule);

    let prev = useGraphStore.getState();
    const unsubGraph = useGraphStore.subscribe((g) => {
      if (
        g.nodes !== prev.nodes ||
        g.edges !== prev.edges ||
        g.groupViewStack !== prev.groupViewStack ||
        g.openEditor !== prev.openEditor ||
        g.dockTab !== prev.dockTab
      ) {
        schedule();
      }
      prev = g;
    });

    // Best effort: the next page starts from "send everything" anyway.
    const onPageHide = () => {
      bridge.setLiveVisibility(null).catch(() => {});
    };
    window.addEventListener("pagehide", onPageHide);

    schedule();

    return () => {
      disposed = true;
      window.clearTimeout(timer);
      window.removeEventListener("pagehide", onPageHide);
      unsubFlow();
      unsubGraph();
      bridge.setLiveVisibility(null).catch(() => {});
    };
  }, [flowStore]);

  return null;
}
