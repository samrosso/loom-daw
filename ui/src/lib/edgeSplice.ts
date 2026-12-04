/**
 * "Drop node on wire" splicing (Canvas.tsx). Pure geometry + port-matching —
 * no React/store dependency, same shape as portColors.ts. Two responsibilities:
 *
 * 1. Does a node's bounding rect actually overlap an edge's rendered bezier
 *    path? Sampled against the exact same curve LevelEdge.tsx draws (built
 *    via the same getBezierPath call), not a straight-line approximation —
 *    so the highlighted/spliced wire always agrees with what's on screen.
 * 2. Given a candidate edge, does the node have a free input port and a free
 *    output port matching that edge's kind (audio/midi/control)? If not, the
 *    edge doesn't qualify — e.g. a MIDI-only node can never splice onto an
 *    audio wire, an LFO (control-out only, no inputs) can never splice onto
 *    anything, no special-casing needed for either.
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

// Same lookup as portKindOfPort, but against a NodeId -> NodeDescriptor map
// instead of a raw array — for a caller that's resolving this for every edge
// in the graph in one pass (store.ts's refresh()), building the map once
// turns an O(edges * nodes) scan into O(edges + nodes). findSpliceCandidate
// above only ever resolves a handful of ports per drag-hover frame, so it
// stays on the array-based version rather than paying to build a map it'd
// barely use.
export function portKindOfPortMap(
  nodesById: Map<number, NodeDescriptor>,
  nodeId: number,
  portId: number
): PortKind | undefined {
  return nodesById.get(nodeId)?.ports.find((p) => p.id === portId)?.kind;
}

// One hidden SVGPathElement, reused across calls. getPointAtLength/
// getTotalLength are pure geometry queries that don't need layout, so a
// fully detached element used to be enough for them — but getBBox() is not:
// in Chromium (WebView2), getBBox() needs a real layout object to compute
// from, and silently returns an empty {0,0,0,0} rect for an element that was
// never attached to the document, rather than computing it from the path's
// `d` data the way getTotalLength/getPointAtLength do. So the path lives
// inside a zero-size, overflow-hidden <svg> that IS attached to
// document.body — invisible and out of normal layout flow, but still a real
// rendered node, which is all getBBox() needs.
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

// The four control points of getBezierPath's "M x,y C x,y x,y x,y" string,
// as 8 numbers. Null for any other shape, which falls back to the DOM path.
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

// Fine enough that a polyline of this many pieces is within a fraction of a
// pixel of the curve for any wire on a canvas.
const CUBIC_PIECES = 64;

/**
 * Points every SAMPLE_STEP_PX of arc length along a cubic, plus its end, the
 * same set getPointAtLength gives. Pure arithmetic: the DOM version had to
 * set a path's `d` and query it, and each query forced a style and layout
 * pass of the whole document, which a node drag dirties on every frame
 * (about 8 ms per hit test on a 90-node project).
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

  // Every port handle is Position.Right (source) / Position.Left (target) —
  // PortRow's one fixed convention (DeviceNode.tsx), reused verbatim by
  // every node renderer in the app, so this never needs to vary per node.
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
    // A cubic bezier never leaves the bounds of its four control points, so an
    // edge whose control bounds miss the rect is rejected on arithmetic alone.
    if (!rectsIntersect(rect, controlBounds(cubic))) return null;
    return sampleCubic(cubic);
  }

  // Any other path shape: let the DOM measure it.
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

// Best free-or-first port of a given kind/direction on the node, excluding
// whichever of the node's own ports are already wired to something else —
// mirrors what dragging a fresh wire onto that node by hand would land on.
function pickPort(
  candidates: NodeDescriptor["ports"],
  connectedPortIds: Set<number>
): { id: number } | undefined {
  return candidates.find((p) => !connectedPortIds.has(p.id)) ?? candidates[0];
}

// Palette double-click placement (Canvas.tsx's pendingCenterAdd effect) —
// does this candidate rect cross any existing edge's rendered path? Same
// sampled-point test findSpliceCandidate runs per edge below, minus the
// splice-specific port matching/scoring: this only needs a plain yes/no
// "does it cross a cable," not a best candidate to splice onto.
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
    // A node can't splice onto one of its own existing wires.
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
