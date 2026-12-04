/**
 * The only edge renderer. Registered as `edgeTypes.level`.
 *
 * Level thickness and glow paint in live/overlay/LiveWires.ts.
 * So meter ticks re-render no wire and write no DOM.
 */
import { getBezierPath, type EdgeProps } from "@xyflow/react";
import { useGraphStore } from "@/store";
import { useLiveWire } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";

// BaseEdge's default hit-test stroke width.
const EDGE_INTERACTION_WIDTH = 20;
const BASE_STROKE_WIDTH = 2;

/**
 * Never write live levels into this SVG path.
 * Stroke and filter writes cost 60 fps dropping to 17.
 */

// Splice preview. White and dashed, unlike any port color.
const CANDIDATE_GLOW_COLOR = "rgba(255, 255, 255, 0.95)";
const CANDIDATE_EXTRA_STROKE_WIDTH = 2;
const CANDIDATE_GLOW_BLUR_PX = 14;

// Delete preview: solid red. Resolved at render.
// A module-level read would precede the stylesheet.
const pendingDeleteColor = () => tokenColor("red-500");
const pendingDeleteGlowColor = () => tokenColor("red-500", 0.95);
const PENDING_DELETE_EXTRA_STROKE_WIDTH = 2;
const PENDING_DELETE_GLOW_BLUR_PX = 14;

export function LevelEdge({
  id,
  sourceX,
  sourceY,
  sourcePosition,
  targetX,
  targetY,
  targetPosition,
  style,
  markerEnd,
}: EdgeProps) {
  const edgeId = Number(id);
  const isSpliceCandidate = useGraphStore((s) => s.spliceCandidateEdgeId === edgeId);
  const isPendingDelete = useGraphStore((s) => s.pendingDeleteEdgeId === edgeId);
  // Rendering multiplier only. Hot signals can exceed unity.
  // So level and intensity are clamped together.
  const meterIntensity = useGraphStore((s) => s.meterIntensity);

  const [path] = getBezierPath({ sourceX, sourceY, sourcePosition, targetX, targetY, targetPosition });

  const color = isPendingDelete ? pendingDeleteColor() : (style?.stroke as string | undefined) ?? PORT_COLORS.audio;

  // Suppressed while a splice or delete preview owns the look.
  useLiveWire({ edgeId, d: path, color, intensity: meterIntensity, suppressed: isPendingDelete || isSpliceCandidate });

  const strokeWidth =
    BASE_STROKE_WIDTH +
    (isPendingDelete ? PENDING_DELETE_EXTRA_STROKE_WIDTH : isSpliceCandidate ? CANDIDATE_EXTRA_STROKE_WIDTH : 0);
  const filter = isPendingDelete
    ? `drop-shadow(0 0 ${PENDING_DELETE_GLOW_BLUR_PX}px ${pendingDeleteGlowColor()})`
    : isSpliceCandidate
      ? `drop-shadow(0 0 ${CANDIDATE_GLOW_BLUR_PX}px ${CANDIDATE_GLOW_COLOR})`
      : undefined;

  // BaseEdge's two paths, hand-written because it gives no ref.
  return (
    <>
      <path
        d={path}
        fill="none"
        className="react-flow__edge-path"
        markerEnd={markerEnd}
        style={{
          ...style,
          stroke: isPendingDelete ? pendingDeleteColor() : style?.stroke,
          strokeWidth,
          filter,
          strokeDasharray: isSpliceCandidate && !isPendingDelete ? "6 4" : undefined,
        }}
      />
      <path d={path} fill="none" strokeOpacity={0} strokeWidth={EDGE_INTERACTION_WIDTH} className="react-flow__edge-interaction" />
    </>
  );
}
