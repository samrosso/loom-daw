/**
 * Ctrl+click auto-connect and its Ctrl+hover preview cable.
 * Compatible: opposite direction, same kind, as drag rules.
 * Closest is plain distance. Wired ports are not penalised.
 */
import type { NodeDescriptor, PortDirection, PortKind } from "@/types";
import type { InternalNode } from "@xyflow/react";
import { handleCenter } from "@/lib/handleGeometry";

export interface HandleRef {
  nodeId: string;
  handleId: string;
  /** React Flow naming: source is output. */
  type: "source" | "target";
}

export interface EdgeEndpoints {
  source: string;
  sourceHandle?: string | null;
  target: string;
  targetHandle?: string | null;
}

/**
 * Reads a rendered handle element back into its identity.
 * Only place knowing `data-nodeid`, `data-handleid` and classes.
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

/** React Flow handle type to port direction. */
export const directionOfHandleType = (type: "source" | "target"): PortDirection =>
  type === "source" ? "out" : "in";
const handleTypeOfDirection = (direction: PortDirection): "source" | "target" =>
  direction === "out" ? "source" : "target";

/**
 * Filter by direction too, not just id.
 * Group boundary ports reuse ids on both sides.
 */
function portKindOf(node: NodeDescriptor | undefined, handleId: string, direction: PortDirection) {
  return node?.ports.find((p) => String(p.id) === handleId && p.direction === direction)?.kind;
}

export interface NearestPortResult {
  nodeId: string;
  portId: number;
  kind: PortKind;
}

/** Null if none. `nodes` must be current scope only. */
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

  // Skip already wired pairs, avoiding duplicate wires.
  // Other wires on an occupied port stay allowed.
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
    // Self wiring is always a rejected cycle.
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
