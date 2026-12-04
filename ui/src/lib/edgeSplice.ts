/**
 * Drop-on-wire splicing: pure geometry and port matching.
 * Samples the same bezier LevelEdge.tsx draws.
 * Needs a free input and output of the edge's kind.
 */
import { Position, getBezierPath, type InternalNode } from "@xyflow/react";
import { handleCenter } from "@/lib/handleGeometry";
import type { NodeDescriptor, PortKind } from "@/types";

export interface Rect {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface EdgeLike {
  id: string;
  source: string;
  sourceHandle?: string | null;
  target: string;
  targetHandle?: string | null;
}

export interface SpliceCandidate {
  edgeId: number;
  inPort: number;
  outPort: number;
}

const SAMPLE_STEP_PX = 8;

export function portKindOfPort(nodes: NodeDescriptor[], nodeId: number, portId: number): PortKind | undefined {
  return nodes.find((n) => n.id === nodeId)?.ports.find((p) => p.id === portId)?.kind;
}

// Map variant for whole-graph passes: avoids O(edges * nodes).
export function portKindOfPortMap(
  nodesById: Map<number, NodeDescriptor>,
  nodeId: number,
  portId: number
): PortKind | undefined {
  return nodesById.get(nodeId)?.ports.find((p) => p.id === portId)?.kind;
}

// One hidden SVGPathElement, reused.
// getBBox() returns zeros on detached elements in Chromium.
// So it sits in a zero size, attached <svg>.
let scratchPath: SVGPathElement | null = null;
function getScratchPath(): SVGPathElement {
  if (!scratchPath) {
    const svgNs = "http://www.w3.org/2000/svg";
    const host = document.createElementNS(svgNs, "svg");
    host.setAttribute("width", "0");
    host.setAttribute("height", "0");
    host.style.position = "absolute";
    host.style.overflow = "hidden";
    scratchPath = document.createElementNS(svgNs, "path");
    host.appendChild(scratchPath);
    document.body.appendChild(host);
  }
  return scratchPath;
}

function rectsIntersect(a: Rect, b: { x: number; y: number; width: number; height: number }): boolean {
  return a.x <= b.x + b.width && a.x + a.width >= b.x && a.y <= b.y + b.height && a.y + a.height >= b.y;
}

// Control points of getBezierPath's string. Null falls back.
const PATH_NUMBER = /-?\d+(?:\.\d+)?(?:e[-+]?\d+)?/gi;
function cubicOf(path: string): number[] | null {
  const nums = path.match(PATH_NUMBER);
  if (nums === null || nums.length !== 8) return null;
  return nums.map(Number);
}

function controlBounds(c: number[]): Rect {
  const minX = Math.min(c[0], c[2], c[4], c[6]);
  const minY = Math.min(c[1], c[3], c[5], c[7]);
  return { x: minX, y: minY, width: Math.max(c[0], c[2], c[4], c[6]) - minX, height: Math.max(c[1], c[3], c[5], c[7]) - minY };
}

// Fine enough to be subpixel on any wire.
const CUBIC_PIECES = 64;

/**
 * Samples every SAMPLE_STEP_PX of arc length, plus the end.
 * Pure math: DOM queries forced layout each drag frame.
 * That cost about 8 ms on 90 nodes.
 */
function sampleCubic(c: number[]): { x: number; y: number }[] {
  const at = (t: number) => {
    const u = 1 - t;
    const a = u * u * u;
    const b = 3 * u * u * t;
    const d = 3 * u * t * t;
    const e = t * t * t;
    return { x: a * c[0] + b * c[2] + d * c[4] + e * c[6], y: a * c[1] + b * c[3] + d * c[5] + e * c[7] };
  };
  const pts = [at(0)];
  const len = [0];
  for (let i = 1; i <= CUBIC_PIECES; i++) {
    const p = at(i / CUBIC_PIECES);
    const q = pts[i - 1];
    pts.push(p);
    len.push(len[i - 1] + Math.hypot(p.x - q.x, p.y - q.y));
  }
  const total = len[CUBIC_PIECES];
  const out: { x: number; y: number }[] = [];
  let j = 1;
  for (let d = 0; d <= total; d += SAMPLE_STEP_PX) {
    while (j < CUBIC_PIECES && len[j] < d) j++;
    const span = len[j] - len[j - 1];
    const f = span > 0 ? (d - len[j - 1]) / span : 0;
    const a = pts[j - 1];
    const b = pts[j];
    out.push({ x: a.x + (b.x - a.x) * f, y: a.y + (b.y - a.y) * f });
  }
  out.push(pts[CUBIC_PIECES]);
  return out;
}

function sampleEdgePath(
  edge: EdgeLike,
  getInternalNode: (id: string) => InternalNode | undefined,
  rect: Rect
): { x: number; y: number }[] | null {
  if (edge.sourceHandle == null || edge.targetHandle == null) return null;

  const sourceNode = getInternalNode(edge.source);
  const targetNode = getInternalNode(edge.target);
  if (!sourceNode || !targetNode) return null;

  const source = handleCenter(sourceNode, edge.sourceHandle, "source");
  const target = handleCenter(targetNode, edge.targetHandle, "target");
  if (!source || !target) return null;

  // Handles are always Right source, Left target.
  const [path] = getBezierPath({
    sourceX: source.x,
    sourceY: source.y,
    sourcePosition: Position.Right,
    targetX: target.x,
    targetY: target.y,
    targetPosition: Position.Left,
  });

  const cubic = cubicOf(path);
  if (cubic !== null) {
    // A bezier stays inside its control bounds: reject early.
    if (!rectsIntersect(rect, controlBounds(cubic))) return null;
    return sampleCubic(cubic);
  }

  // Other path shapes: let the DOM measure.
  const pathEl = getScratchPath();
  pathEl.setAttribute("d", path);
  const bbox = pathEl.getBBox();
  if (!rectsIntersect(rect, bbox)) return null;
  const length = pathEl.getTotalLength();
  const points: { x: number; y: number }[] = [];
  for (let d = 0; d <= length; d += SAMPLE_STEP_PX) points.push(pathEl.getPointAtLength(d));
  points.push(pathEl.getPointAtLength(length));
  return points;
}

function rectContains(rect: Rect, point: { x: number; y: number }): boolean {
  return (
    point.x >= rect.x && point.x <= rect.x + rect.width && point.y >= rect.y && point.y <= rect.y + rect.height
  );
}

// Free port first, like a hand-dragged wire.
function pickPort(
  candidates: NodeDescriptor["ports"],
  connectedPortIds: Set<number>
): { id: number } | undefined {
  return candidates.find((p) => !connectedPortIds.has(p.id)) ?? candidates[0];
}

// Yes or no cable crossing test, for palette placement.
export function rectIntersectsAnyEdge(
  rect: Rect,
  edges: EdgeLike[],
  getInternalNode: (id: string) => InternalNode | undefined
): boolean {
  return edges.some((edge) => {
    const points = sampleEdgePath(edge, getInternalNode, rect);
    return points !== null && points.some((p) => rectContains(rect, p));
  });
}

export function findSpliceCandidate(params: {
  node: NodeDescriptor;
  rect: Rect;
  nodes: NodeDescriptor[];
  edges: EdgeLike[];
  getInternalNode: (id: string) => InternalNode | undefined;
}): SpliceCandidate | null {
  const { node, rect, nodes, edges, getInternalNode } = params;
  const nodeIdStr = String(node.id);

  const connectedInputPortIds = new Set(
    edges.filter((e) => e.target === nodeIdStr).map((e) => Number(e.targetHandle))
  );
  const connectedOutputPortIds = new Set(
    edges.filter((e) => e.source === nodeIdStr).map((e) => Number(e.sourceHandle))
  );

  let best: (SpliceCandidate & { score: number }) | null = null;

  for (const edge of edges) {
    // Never splice onto the node's own wires.
    if (edge.source === nodeIdStr || edge.target === nodeIdStr) continue;

    const points = sampleEdgePath(edge, getInternalNode, rect);
    if (!points) continue;

    const score = points.reduce((count, p) => count + (rectContains(rect, p) ? 1 : 0), 0);
    if (score === 0) continue;

    const kind = portKindOfPort(nodes, Number(edge.source), Number(edge.sourceHandle));
    if (!kind) continue;

    const inputs = node.ports.filter((p) => p.direction === "in" && p.kind === kind);
    const outputs = node.ports.filter((p) => p.direction === "out" && p.kind === kind);
    if (inputs.length === 0 || outputs.length === 0) continue;

    const inPort = pickPort(inputs, connectedInputPortIds);
    const outPort = pickPort(outputs, connectedOutputPortIds);
    if (!inPort || !outPort) continue;

    if (!best || score > best.score) {
      best = { edgeId: Number(edge.id), inPort: inPort.id, outPort: outPort.id, score };
    }
  }

  return best ? { edgeId: best.edgeId, inPort: best.inPort, outPort: best.outPort } : null;
}
