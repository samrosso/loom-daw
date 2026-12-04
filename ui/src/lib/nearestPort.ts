/**
 * Ctrl+click a port to auto-connect it to the closest compatible one, and
 * the gray preview cable that Ctrl+hover draws to show where that click
 * would land (PortConnectPreview.tsx). Pure lookup + geometry, no React or
 * store dependency — same shape as edgeSplice.ts, which it shares
 * handleGeometry.ts's handleCenter with.
 *
 * "Compatible" is deliberately the same rule the drag path already enforces
 * on both ends: opposite direction, identical port kind (Canvas.tsx's
 * isValidConnection client-side, GraphModel::connect's portKindsCompatible
 * server-side). "Closest" is straight Euclidean distance between the two
 * handle centres, unweighted — an already-wired port is not penalised, so
 * the result is exactly the port the user can see is nearest, with no
 * hidden ranking to reason about.
 */
import type { NodeDescriptor, PortDirection, PortKind } from "@/types";
import type { InternalNode } from "@xyflow/react";
import { handleCenter } from "@/lib/handleGeometry";

export interface HandleRef {
  nodeId: string;
  handleId: string;
  /** React Flow's own naming: a source handle is an output port. */
  type: "source" | "target";
}

export interface EdgeEndpoints {
  source: string;
  sourceHandle?: string | null;
  target: string;
  targetHandle?: string | null;
}

/**
 * Reads one of React Flow's rendered handle elements back into the identity
 * its callbacks use. Both consumers of this module start from a DOM element
 * rather than a React Flow event — Ctrl+click intercepts the pointer above
 * the handle (Canvas.tsx), Ctrl+hover reads `:hover` off the document — so
 * this is the single place that knows the attribute/class contract React
 * Flow's Handle renders with (`data-nodeid`, `data-handleid`, and a
 * `source`/`target` class).
 */
export function readHandleElement(el: Element | null | undefined): HandleRef | null {
  if (!(el instanceof HTMLElement)) return null;
  const nodeId = el.getAttribute("data-nodeid");
  const handleId = el.getAttribute("data-handleid");
  if (!nodeId || !handleId) return null;
  const type = el.classList.contains("source") ? "source" : el.classList.contains("target") ? "target" : null;
  if (!type) return null;
  return { nodeId, handleId, type };
}

/** React Flow's handle type for a port of this direction, and vice versa. */
export const directionOfHandleType = (type: "source" | "target"): PortDirection =>
  type === "source" ? "out" : "in";
const handleTypeOfDirection = (direction: PortDirection): "source" | "target" =>
  direction === "out" ? "source" : "target";

/**
 * Must filter by direction, not just id: a Group node's mirrored boundary
 * ports reuse the SAME id on both sides (GroupInput's and GroupOutput's
 * port-id counters are independent — see ProjectController::
 * addGroupPortToTree), so an id-only lookup can resolve to the wrong port's
 * kind. GraphModel::findPort (backend) keys on (id, direction) for the same
 * reason, as does Canvas.tsx's own findPortKind.
 */
function portKindOf(node: NodeDescriptor | undefined, handleId: string, direction: PortDirection) {
  return node?.ports.find((p) => String(p.id) === handleId && p.direction === direction)?.kind;
}

export interface NearestPortResult {
  nodeId: string;
  portId: number;
  kind: PortKind;
}

/**
 * The compatible port nearest to `from`, or null if there is none. `nodes`
 * is expected to be the nodes of the current canvas scope only — a group's
 * contents are never a candidate for a wire drawn at the root, and vice
 * versa, exactly as with a hand-drawn one.
 */
export function findNearestCompatiblePort(params: {
  from: HandleRef;
  nodes: NodeDescriptor[];
  edges: EdgeEndpoints[];
  getInternalNode: (id: string) => InternalNode | undefined;
}): NearestPortResult | null {
  const { from, nodes, edges, getInternalNode } = params;

  const fromDirection = directionOfHandleType(from.type);
  const fromNode = nodes.find((n) => String(n.id) === from.nodeId);
  const kind = portKindOf(fromNode, from.handleId, fromDirection);
  if (!kind) return null;

  const fromInternal = getInternalNode(from.nodeId);
  if (!fromInternal) return null;
  const origin = handleCenter(fromInternal, from.handleId, from.type);
  if (!origin) return null;

  const wantDirection: PortDirection = fromDirection === "out" ? "in" : "out";
  const wantType = handleTypeOfDirection(wantDirection);

  // Skipping a pair that is already wired is not a ranking preference — it
  // is what stops a second Ctrl+click on the same port from either being
  // rejected or stacking a duplicate wire on top of the first. Adding a
  // SECOND wire to an already-occupied port is still allowed, exactly as a
  // plain drag-connect does; only this exact pair is excluded.
  const alreadyWired = new Set(
    edges.map((e) => `${e.source}/${e.sourceHandle}->${e.target}/${e.targetHandle}`)
  );
  const pairKey = (otherNodeId: string, otherPortId: number) =>
    from.type === "source"
      ? `${from.nodeId}/${from.handleId}->${otherNodeId}/${otherPortId}`
      : `${otherNodeId}/${otherPortId}->${from.nodeId}/${from.handleId}`;

  let best: (NearestPortResult & { distanceSq: number }) | null = null;

  for (const node of nodes) {
    const nodeId = String(node.id);
    // A node wiring into itself is always a one-node cycle, which
    // GraphModel::connect rejects outright unless the SCC contains a
    // FeedbackDelay — and a FeedbackDelay is two graph nodes, so even there
    // the two ends are never the same node. Cheaper to skip here than to
    // let the backend refuse it.
    if (nodeId === from.nodeId) continue;

    const internal = getInternalNode(nodeId);
    if (!internal) continue;

    for (const port of node.ports) {
      if (port.direction !== wantDirection || port.kind !== kind) continue;
      if (alreadyWired.has(pairKey(nodeId, port.id))) continue;

      const centre = handleCenter(internal, String(port.id), wantType);
      if (!centre) continue;

      const dx = centre.x - origin.x;
      const dy = centre.y - origin.y;
      const distanceSq = dx * dx + dy * dy;
      if (!best || distanceSq < best.distanceSq) best = { nodeId, portId: port.id, kind, distanceSq };
    }
  }

  return best ? { nodeId: best.nodeId, portId: best.portId, kind: best.kind } : null;
}
