/**
 * The main canvas camera, for code outside its ReactFlowProvider.
 * Canvas.tsx registers it while mounted.
 */
import type { ReactFlowInstance } from "@xyflow/react";
import type { LoomEdge, LoomNode } from "@/store";

export type CanvasCamera = Pick<ReactFlowInstance<LoomNode, LoomEdge>, "getViewport" | "setViewport" | "fitView">;

let camera: CanvasCamera | null = null;

export function setCanvasCamera(next: CanvasCamera | null): void {
  camera = next;
}

export function canvasCamera(): CanvasCamera | null {
  return camera;
}
