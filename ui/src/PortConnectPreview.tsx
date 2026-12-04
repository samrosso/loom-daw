/**
 * The gray preview cable for Ctrl+click auto-connect (Canvas.tsx's
 * handlePortMouseDownCapture): while Ctrl is held, hovering a port draws
 * the wire that clicking would actually create, from that port to the
 * nearest compatible one. Same lookup the click itself runs
 * (lib/nearestPort.ts), so the preview can never disagree with the result.
 *
 * Deliberately self-contained rather than lifted into Canvas: a port hover
 * would otherwise re-render the whole canvas on every pointer crossing.
 * Here the hover listener is only installed while Ctrl is actually down, so
 * ordinary mousing over ports costs nothing at all.
 *
 * The cable reuses React Flow's own connection-line classes verbatim
 * (`react-flow__connectionline` / `react-flow__connection` /
 * `react-flow__connection-path`) instead of restating its colour and width,
 * so it stays identical to the cable a real drag draws — including if that
 * ever gets themed. Drawn inside a ViewportPortal, so the coordinates below
 * are plain flow coordinates with no pan/zoom math of our own;
 * `vector-effect: non-scaling-stroke` is what keeps it a constant 1px at
 * any zoom, the way the real drag cable (which lives in screen space) is.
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

  // Same held-modifier keydown/keyup/blur shape as Canvas.tsx's own Shift
  // tracking, including the blur reset so a Ctrl released while focus was
  // elsewhere (alt-tab) can't leave the preview stuck on screen.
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
    // Pressing Ctrl while the pointer is ALREADY parked on a port has to
    // show the preview without waiting for a pointer move, so seed from
    // whatever :hover currently matches rather than only from the listener
    // below. mouseover (not mousemove) is enough for everything after that:
    // it fires once per element crossing, and moving off a handle onto
    // anything else fires it again with a non-handle target, which clears.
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

  // Every port handle is Position.Right (source) / Position.Left (target) —
  // PortRow's one fixed convention (DeviceNode.tsx), reused by every node
  // renderer, so the output end is always the one that leaves rightwards
  // regardless of which end the pointer is on.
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
