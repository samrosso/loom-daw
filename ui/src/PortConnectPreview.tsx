/**
 * Gray preview cable for Ctrl+click auto-connect.
 * Uses the click's own lookup, so they always agree.
 *
 * Kept out of Canvas to avoid whole-canvas re-renders.
 * The hover listener exists only while Ctrl is down.
 * Reuses React Flow's connection-line classes.
 */
import { useEffect, useState } from "react";
import { Position, ViewportPortal, getBezierPath, useReactFlow } from "@xyflow/react";
import type { LoomEdge, LoomNode } from "@/store";
import { handleCenter } from "@/lib/handleGeometry";
import { findNearestCompatiblePort, readHandleElement, type HandleRef } from "@/lib/nearestPort";

const HANDLE_SELECTOR = ".react-flow__handle";

export function PortConnectPreview({ nodes, edges }: { nodes: LoomNode[]; edges: LoomEdge[] }) {
  const { getInternalNode } = useReactFlow<LoomNode, LoomEdge>();
  const [ctrlDown, setCtrlDown] = useState(false);
  const [hovered, setHovered] = useState<HandleRef | null>(null);

  // Blur reset, so a released Ctrl can't stick.
  useEffect(() => {
    function onKeyDown(e: KeyboardEvent) {
      if (e.key === "Control") setCtrlDown(true);
    }
    function onKeyUp(e: KeyboardEvent) {
      if (e.key === "Control") setCtrlDown(false);
    }
    function onBlur() {
      setCtrlDown(false);
    }
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("keyup", onKeyUp);
    window.addEventListener("blur", onBlur);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("keyup", onKeyUp);
      window.removeEventListener("blur", onBlur);
    };
  }, []);

  useEffect(() => {
    if (!ctrlDown) {
      setHovered(null);
      return;
    }
    // Seed from :hover: Ctrl may be pressed while parked.
    setHovered(readHandleElement(document.querySelector(`${HANDLE_SELECTOR}:hover`)));

    function onMouseOver(e: MouseEvent) {
      const el = e.target instanceof Element ? e.target.closest(HANDLE_SELECTOR) : null;
      setHovered(readHandleElement(el));
    }
    document.addEventListener("mouseover", onMouseOver);
    return () => document.removeEventListener("mouseover", onMouseOver);
  }, [ctrlDown]);

  if (!ctrlDown || !hovered) return null;

  const nearest = findNearestCompatiblePort({
    from: hovered,
    nodes: nodes.map((n) => n.data),
    edges,
    getInternalNode,
  });
  if (!nearest) return null;

  const fromInternal = getInternalNode(hovered.nodeId);
  const toInternal = getInternalNode(nearest.nodeId);
  if (!fromInternal || !toInternal) return null;

  const toType = hovered.type === "source" ? "target" : "source";
  const origin = handleCenter(fromInternal, hovered.handleId, hovered.type);
  const destination = handleCenter(toInternal, String(nearest.portId), toType);
  if (!origin || !destination) return null;

  // Source handles are always right, targets left.
  const [source, target] = hovered.type === "source" ? [origin, destination] : [destination, origin];
  const [path] = getBezierPath({
    sourceX: source.x,
    sourceY: source.y,
    sourcePosition: Position.Right,
    targetX: target.x,
    targetY: target.y,
    targetPosition: Position.Left,
  });

  return (
    <ViewportPortal>
      <svg className="react-flow__connectionline">
        <g className="react-flow__connection">
          <path className="react-flow__connection-path" d={path} vectorEffect="non-scaling-stroke" />
        </g>
      </svg>
    </ViewportPortal>
  );
}
