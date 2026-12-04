/**
 * The canvas's per-wire volume/MIDI-activity visualizer. Registered as
 * `edgeTypes.level` in Canvas.tsx; store.ts's toFlowEdge sets every edge's
 * `type` to "level" so this is the only edge renderer in the app.
 *
 * The wire's level-dependent thickness and glow are painted on the live wire
 * layer (live/overlay/LiveWires.ts) beneath this path, so the ~30Hz
 * meter-update tick re-renders no wire and writes no DOM at all. The SVG path
 * stays static: the base stroke, hit testing, selection and the splice and
 * pending-delete previews below.
 */
import { getBezierPath, type EdgeProps } from "@xyflow/react";
import { useGraphStore } from "@/store";
import { useLiveWire } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";

// BaseEdge's own default interaction (hit-test) stroke width.
const EDGE_INTERACTION_WIDTH = 20;
const BASE_STROKE_WIDTH = 2;

/**
 * History: this wire used to write its stroke width and a `drop-shadow`
 * filter at the live level, quantized and with the glow dropped below a floor,
 * and with no CSS transition (a transition on stroke-width or filter re-laid-out
 * and re-rastered every wire on every frame). Even so, the writes and the filter
 * render surfaces were the largest remaining cost of a playing graph once the
 * nodes were static: hiding the wires took it from 17 to 60 fps. The level
 * look (thickness 2..6, glow up to 6px at half opacity, quantized to 32 steps,
 * no glow below 0.12) now lives in LiveWires.ts, and this component renders the
 * same static markup whatever the level.
 */

// "Drop node on wire" splicing (Canvas.tsx) — the live drag highlight. White
// rather than any PORT_COLORS entry so it reads as a distinct UI state layered
// on top of the wire's own audio/midi/control color, not a fourth port kind;
// dashed rather than solid so it visually reads as a preview, not yet committed.
const CANDIDATE_GLOW_COLOR = "rgba(255, 255, 255, 0.95)";
const CANDIDATE_EXTRA_STROKE_WIDTH = 2;
const CANDIDATE_GLOW_BLUR_PX = 14;

// Shift+hover-to-delete preview (Canvas.tsx's pendingDeleteEdgeId, set
// either by Shift+hovering this wire directly or by Shift+hovering an
// already-occupied input port it feeds — see PortRow in DeviceNode.tsx).
// Solid red, not dashed like the splice candidate above, since this reads
// as "about to be destroyed" rather than "a preview of a new connection."
// red-500, resolved at render: a module-level read would run before the
// stylesheet loads.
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
  // Settings.tsx's "Wire visualizer intensity" slider (0..2, default 1) is a
  // pure rendering multiplier - it never touches the actual metering math,
  // just how strongly the wire layer reacts to it. A hot signal can also
  // momentarily exceed unity on its own (a plugin/gain stage clipping above
  // 0dBFS is a real, not hypothetical, case here); both are clamped together
  // so the glow/thickness never overshoots their intended visual range.
  const meterIntensity = useGraphStore((s) => s.meterIntensity);

  const [path] = getBezierPath({ sourceX, sourceY, sourcePosition, targetX, targetY, targetPosition });

  const color = isPendingDelete ? pendingDeleteColor() : (style?.stroke as string | undefined) ?? PORT_COLORS.audio;

  // The level-dependent look is the wire layer's job. While a splice or
  // pending-delete preview owns the wire's look, the layer paints nothing for it.
  useLiveWire({ edgeId, d: path, color, intensity: meterIntensity, suppressed: isPendingDelete || isSpliceCandidate });

  const strokeWidth =
    BASE_STROKE_WIDTH +
    (isPendingDelete ? PENDING_DELETE_EXTRA_STROKE_WIDTH : isSpliceCandidate ? CANDIDATE_EXTRA_STROKE_WIDTH : 0);
  const filter = isPendingDelete
    ? `drop-shadow(0 0 ${PENDING_DELETE_GLOW_BLUR_PX}px ${pendingDeleteGlowColor()})`
    : isSpliceCandidate
      ? `drop-shadow(0 0 ${CANDIDATE_GLOW_BLUR_PX}px ${CANDIDATE_GLOW_COLOR})`
      : undefined;

  // Wire deletion (Shift+click on the path itself - Canvas.tsx's
  // onEdgeClick) has no rendering footprint here, unlike the old always-on
  // "x" button this replaced; select-then-Delete-key and the right-click
  // "Delete Wire" menu item still exist alongside it.
  //
  // The two <path>s are BaseEdge's own output (same class names, same
  // interaction width), written out by hand only because BaseEdge gives no
  // ref to the visible one.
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
