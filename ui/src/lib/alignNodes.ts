/**
 * Multi-selection context menu (ContextMenu.tsx's SelectionMenuContent):
 * pure layout math behind its Align / Distribute submenu. Takes the selected
 * nodes' current positions and measured sizes, returns only the nodes whose
 * position actually changes, so the store's moveNodes never pays a bridge
 * round trip (and an undo step) for a node already in place.
 *
 * A node React Flow hasn't measured yet counts as 0x0. That only happens for
 * a node created in the same frame, which can't be part of a selection the
 * user just right-clicked.
 */
import type { LoomNode } from "@/store";

export type AlignMode =
  | "left"
  | "center"
  | "right"
  | "top"
  | "middle"
  | "bottom"
  | "distribute-h"
  | "distribute-v";

type Box = { id: string; x: number; y: number; w: number; h: number };

function toBox(n: LoomNode): Box {
  return {
    id: n.id,
    x: n.position.x,
    y: n.position.y,
    w: n.measured?.width ?? n.width ?? 0,
    h: n.measured?.height ?? n.height ?? 0,
  };
}

// Even gaps between neighbours, outermost two nodes stay put. Gaps go
// negative when the nodes overlap more than the span allows; they then
// overlap evenly instead, which still reads as "distributed".
function distribute(boxes: Box[], axis: "x" | "y"): Map<string, number> {
  const size = axis === "x" ? "w" : "h";
  const sorted = [...boxes].sort((a, b) => a[axis] + a[size] / 2 - (b[axis] + b[size] / 2));
  const first = sorted[0];
  const last = sorted[sorted.length - 1];
  const span = last[axis] + last[size] - first[axis];
  const occupied = sorted.reduce((sum, b) => sum + b[size], 0);
  const gap = (span - occupied) / (sorted.length - 1);
  const out = new Map<string, number>();
  let cursor = first[axis];
  for (const b of sorted) {
    out.set(b.id, cursor);
    cursor += b[size] + gap;
  }
  return out;
}

export function alignedPositions(
  nodes: LoomNode[],
  mode: AlignMode
): { nodeId: string; position: { x: number; y: number } }[] {
  if (nodes.length < 2) return [];
  const boxes = nodes.map(toBox);
  const minX = Math.min(...boxes.map((b) => b.x));
  const maxX = Math.max(...boxes.map((b) => b.x + b.w));
  const minY = Math.min(...boxes.map((b) => b.y));
  const maxY = Math.max(...boxes.map((b) => b.y + b.h));

  let distributed: Map<string, number> | null = null;
  if (mode === "distribute-h" || mode === "distribute-v") {
    if (boxes.length < 3) return [];
    distributed = distribute(boxes, mode === "distribute-h" ? "x" : "y");
  }

  const result: { nodeId: string; position: { x: number; y: number } }[] = [];
  for (const b of boxes) {
    let { x, y } = b;
    switch (mode) {
      case "left":
        x = minX;
        break;
      case "center":
        x = (minX + maxX) / 2 - b.w / 2;
        break;
      case "right":
        x = maxX - b.w;
        break;
      case "top":
        y = minY;
        break;
      case "middle":
        y = (minY + maxY) / 2 - b.h / 2;
        break;
      case "bottom":
        y = maxY - b.h;
        break;
      case "distribute-h":
        x = distributed!.get(b.id)!;
        break;
      case "distribute-v":
        y = distributed!.get(b.id)!;
        break;
    }
    x = Math.round(x);
    y = Math.round(y);
    if (x !== b.x || y !== b.y) result.push({ nodeId: b.id, position: { x, y } });
  }
  return result;
}
