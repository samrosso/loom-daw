/**
 * Port handle positions in canvas space, pure geometry.
 * Shared by edgeSplice.ts and nearestPort.ts.
 */
import type { InternalNode } from "@xyflow/react";

export function handleCenter(
  node: InternalNode,
  handleId: string,
  type: "source" | "target"
): { x: number; y: number } | null {
  // Handle coords are relative to positionAbsolute.
  const handle = node.internals.handleBounds?.[type]?.find((h) => h.id === handleId);
  if (!handle) return null;
  return {
    x: node.internals.positionAbsolute.x + handle.x + handle.width / 2,
    y: node.internals.positionAbsolute.y + handle.y + handle.height / 2,
  };
}
