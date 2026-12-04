/**
 * SaturationCurveEditor — the Saturation node's "Edit" button target, drawn
 * in EditorPanel.tsx's bottom panel. Edits the Custom mode's transfer curve
 * (data.curvePoints) on the shared CurvePointCanvas.tsx.
 *
 * Differences from the CurveLfo editor:
 *  - x reads shaper input -1..+1, y the output. A faint identity diagonal is
 *    the "no saturation" guide.
 *  - The curve never wraps: both end points are pinned in x (0 and 1) and
 *    past them the value holds, so the curve hard-clips at its own ends.
 *  - Mirror (editor-only, on by default, not persisted) keeps edits odd-
 *    symmetric: an edit on one half is reflected onto the other with y
 *    negated (saturationShared.ts's mirrorCurve). An asymmetric curve stays
 *    as it is until the next edit, which rebuilds it from the edited side.
 *  - A live dot rides the curve at the current peak shaper input, from the
 *    saturation-state-update push (shaperPeak, drive included).
 *  - Copy Mode A asks the backend for Mode A's shape at its current Shape A
 *    (17 points), so the frontend never re-implements a shaper.
 *
 * Commits on pointerup through setSaturationCurve: one undo step per gesture.
 */
import { useState } from "react";
import { useGraphStore } from "@/store";
import * as bridge from "@/bridge";
import { chipButtonClass } from "@/lib/buttonStyles";
import { PORT_COLORS } from "@/lib/portColors";
import { useLiveValue } from "@/live/useLive";
import { evaluateOneShotCurve } from "@/nodes/curveLfoShared";
import { CURVE_CANVAS_WIDTH, CurvePointCanvas, curveYToPixel } from "@/nodes/CurvePointCanvas";
import { GRID_DIVISION_OPTIONS } from "@/nodes/OscillatorWaveformEditor";
import { COPY_MODE_POINT_COUNT, DEFAULT_SATURATION_CURVE, mirrorCurve } from "@/nodes/saturationShared";
import type { CurveLfoPoint } from "@/types";
import { Select } from "@/lib/Select";
import { DockHeader, DockFieldLabel, DockSeparator } from "@/dock/dockSlots";
import { tokenColor } from "@/live/overlay/slotStyle";

const DEFAULT_GRID_DIVISIONS = 8;
// How close to the centre a dragged point may get in Mirror mode.
const MIRROR_CENTRE_GAP = 0.01;

// Mirror keeps each point on the half it started on; the centre point stays put.
function mirrorClampX(x: number, startX: number): number {
  if (startX < 0.5 - MIRROR_CENTRE_GAP / 2) return Math.min(x, 0.5 - MIRROR_CENTRE_GAP);
  if (startX > 0.5 + MIRROR_CENTRE_GAP / 2) return Math.max(x, 0.5 + MIRROR_CENTRE_GAP);
  return 0.5;
}

// The peak shaper input, as a dot on the curve. Its own component so the
// 30Hz push re-renders this circle only, not the canvas.
function LiveInputDot({ nodeId, points }: { nodeId: number; points: CurveLfoPoint[] }) {
  const state = useLiveValue("saturationStates", nodeId);
  if (!state || state.shaperPeak <= 1.0e-4) return null;
  const x = (Math.min(1, state.shaperPeak) + 1) / 2;
  return (
    <circle
      cx={x * CURVE_CANVAS_WIDTH}
      cy={curveYToPixel(evaluateOneShotCurve(points, x))}
      r={5}
      fill="none"
      style={{ stroke: "oklch(var(--loom-color-amber-400))" }}
      strokeWidth={2}
      pointerEvents="none"
    />
  );
}

export function SaturationCurveEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const setSaturationCurve = useGraphStore((s) => s.setSaturationCurve);
  const points = node?.data.curvePoints && node.data.curvePoints.length >= 2 ? node.data.curvePoints : DEFAULT_SATURATION_CURVE;

  const [gridDivisions, setGridDivisions] = useState(DEFAULT_GRID_DIVISIONS);
  const [mirror, setMirror] = useState(true);

  const commit = (next: CurveLfoPoint[]) => void setSaturationCurve(nodeId, next);

  const copyModeA = async () => {
    const ys = await bridge.getSaturationModeACurve(nodeId, COPY_MODE_POINT_COUNT);
    if (!Array.isArray(ys) || ys.length < 2) return;
    commit(ys.map((y, i) => ({ x: i / (ys.length - 1), y: Math.max(-1, Math.min(1, y)), curve: 0 })));
  };

  return (
    <div className="curve-lfo-editor">
      <DockHeader
        meta={
          <span>
            {points.length} {points.length === 1 ? "point" : "points"}
          </span>
        }
        tools={
          <>
            <button
              type="button"
              onClick={() => setMirror((m) => !m)}
              aria-pressed={mirror}
              title="Keep the curve odd-symmetric: an edit on one half is reflected onto the other"
              className={chipButtonClass(mirror ? "selected" : "neutral")}
            >
              Mirror
            </button>
            <button
              type="button"
              onClick={() => void copyModeA()}
              title="Replace the curve with Mode A's current shape"
              className={chipButtonClass("neutral")}
            >
              Copy Mode A
            </button>
            <DockSeparator />
            <DockFieldLabel>Grid</DockFieldLabel>
            <Select
              className="curve-lfo-editor__grid-select"
              options={GRID_DIVISION_OPTIONS.map((n) => ({ value: n, label: String(n) }))}
              value={gridDivisions}
              onChange={setGridDivisions}
            />
          </>
        }
      />

      <div className="curve-lfo-editor__canvas-wrap">
        <CurvePointCanvas
          points={points}
          onCommit={commit}
          wrap={false}
          pinLast
          constrain={mirror ? (next, focusX) => mirrorCurve(next, focusX <= 0.5 ? "left" : "right") : undefined}
          clampDragX={mirror ? mirrorClampX : undefined}
          gridDivisions={gridDivisions}
          color={PORT_COLORS.audio}
          underlay={
            <line
              x1={0}
              y1={curveYToPixel(-1)}
              x2={CURVE_CANVAS_WIDTH}
              y2={curveYToPixel(1)}
              stroke={tokenColor("neutral-700")}
              strokeWidth={1}
              strokeDasharray="4 4"
            />
          }
          overlay={<LiveInputDot nodeId={nodeId} points={points} />}
        />
      </div>
    </div>
  );
}
