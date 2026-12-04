/**
 * Where a port handle actually sits in canvas space. Pure geometry over
 * React Flow's own measured handle bounds — no React/store dependency, same
 * shape as portColors.ts.
 *
 * Lives in its own module because two unrelated features need the exact same
 * answer: "drop node on wire" splicing (edgeSplice.ts, which samples the
 * bezier a wire actually draws between two handles) and Ctrl+click
 * auto-connect (nearestPort.ts, which ranks candidate ports by distance).
 */
import type { InternalNode } from "@xyflow/react";

export function handleCenter(
  node: InternalNode,
  handleId: string,
  type: "source" | "target"
): { x: number; y: number } | null {
  // Handle.x/y/width/height are relative to the node's own top-left
  // (@xyflow/system's Handle type) — positionAbsolute is what makes this an
  // absolute canvas-space point.
  const handle = node.internals.handleBounds?.[type]?.find((h) => h.id === handleId);
  if (!handle) return null;
  return {
    x: node.internals.positionAbsolute.x + handle.x + handle.width / 2,
    y: node.internals.positionAbsolute.y + handle.y + handle.height / 2,
  };
}
