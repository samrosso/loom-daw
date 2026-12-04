/**
 * Breakpoint canvas for Oscillator and Saturation custom curves.
 * CurveLfoEditor.tsx stays separate: its extras don't fit.
 * Its four base gestures match this file's.
 * Drafts and commits pass through `constrain` when given.
 * One undo step per gesture.
 */
import { useEffect, useRef, useState, type ReactNode } from "react";
import {
  bendTension,
  curvePathD,
  evaluateCurve,
  evaluateOneShotCurve,
  locateSegment,
  MAX_POINTS,
  MIN_POINTS,
} from "@/nodes/curveLfoShared";
import type { CurveLfoPoint } from "@/types";
import { tokenColor } from "@/live/overlay/slotStyle";

export const CURVE_CANVAS_WIDTH = 640;
export const CURVE_CANVAS_HEIGHT = 280;
export const CURVE_CANVAS_MARGIN = 16;
const AMP = CURVE_CANVAS_HEIGHT / 2 - CURVE_CANVAS_MARGIN;
const MID = CURVE_CANVAS_HEIGHT / 2;

const POINT_RADIUS = 6;
const SEGMENT_HIT_TOLERANCE_PX = 16;
const MOVE_THRESHOLD_PX = 3;
const POINT_X_EPSILON = 0.004;

function clamp(v: number, lo: number, hi: number): number {
  return Math.min(hi, Math.max(lo, v));
}

/** Canvas y of curve value `y`, for overlays. */
export function curveYToPixel(y: number): number {
  return MID - y * AMP;
}

function pixelToY(py: number): number {
  return clamp((MID - py) / AMP, -1, 1);
}

function pixelToX(px: number): number {
  return clamp(px / CURVE_CANVAS_WIDTH, 0, 0.999);
}

export interface CurvePointCanvasProps {
  points: CurveLfoPoint[];
  onCommit: (points: CurveLfoPoint[]) => void;
  // true: periodic cycle. false: ends hold flat.
  wrap: boolean;
  // Pins the last point at x 1, undeletable.
  pinLast?: boolean;
  // Rebuilds a draft around the gesture's x.
  constrain?: (points: CurveLfoPoint[], focusX: number) => CurveLfoPoint[];
  // Limits drag x, given the start x.
  clampDragX?: (x: number, startX: number) => number;
  gridDivisions: number;
  color: string;
  // Extra SVG under and over the curve.
  underlay?: ReactNode;
  overlay?: ReactNode;
}

export function CurvePointCanvas({
  points,
  onCommit,
  wrap,
  pinLast = false,
  constrain,
  clampDragX,
  gridDivisions,
  color,
  underlay,
  overlay,
}: CurvePointCanvasProps) {
  const [draftPoints, setDraftPoints] = useState<CurveLfoPoint[] | null>(null);
  const displayPoints = draftPoints ?? points;
  const shaped = (next: CurveLfoPoint[], focusX: number) => (constrain ? constrain(next, focusX) : next);

  const svgRef = useRef<SVGSVGElement>(null);
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  // preserveAspectRatio="none" stretches points; invert it per point.
  const [renderedSize, setRenderedSize] = useState({ width: CURVE_CANVAS_WIDTH, height: CURVE_CANVAS_HEIGHT });
  useEffect(() => {
    const el = svgRef.current;
    if (!el) return;
    const observer = new ResizeObserver((entries) => {
      const box = entries[0]?.contentRect;
      if (box && box.width > 0 && box.height > 0) setRenderedSize({ width: box.width, height: box.height });
    });
    observer.observe(el);
    return () => observer.disconnect();
  }, []);
  const pointScaleX = CURVE_CANVAS_WIDTH / renderedSize.width;
  const pointScaleY = CURVE_CANVAS_HEIGHT / renderedSize.height;

  function localCoords(clientX: number, clientY: number): { x: number; y: number } {
    const rect = svgRef.current?.getBoundingClientRect();
    if (!rect) return { x: 0, y: 0 };
    return {
      x: (clientX - rect.left) * (CURVE_CANVAS_WIDTH / rect.width),
      y: (clientY - rect.top) * (CURVE_CANVAS_HEIGHT / rect.height),
    };
  }

  // One window listener pair per gesture.
  function track(onMove: (ev: PointerEvent) => void, onUp: () => void) {
    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", up);
      dragCleanupRef.current = null;
    }
    function up() {
      cleanup();
      onUp();
    }
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", up);
    dragCleanupRef.current = cleanup;
  }

  function movedPast(ev: PointerEvent, startX: number, startY: number): boolean {
    return Math.abs(ev.clientX - startX) > MOVE_THRESHOLD_PX || Math.abs(ev.clientY - startY) > MOVE_THRESHOLD_PX;
  }

  function beginPointDrag(e: React.PointerEvent, index: number) {
    e.stopPropagation();
    e.preventDefault();

    const startClientX = e.clientX;
    const startClientY = e.clientY;
    const shiftAtPress = e.shiftKey;
    const working = points.map((p) => ({ ...p }));
    const original = working[index];
    const isFirst = index === 0;
    const isLast = index === working.length - 1;
    const xPinned = isFirst || (isLast && pinLast);
    const leftBound = isFirst ? 0 : working[index - 1].x + POINT_X_EPSILON;
    const rightBound = isLast ? 1 - POINT_X_EPSILON : working[index + 1].x - POINT_X_EPSILON;
    let moved = false;

    function recompute(clientX: number, clientY: number) {
      const rect = svgRef.current?.getBoundingClientRect();
      if (!rect) return working;
      const dxPx = (clientX - startClientX) * (CURVE_CANVAS_WIDTH / rect.width);
      const dyPx = (clientY - startClientY) * (CURVE_CANVAS_HEIGHT / rect.height);
      let newX = xPinned
        ? original.x
        : clamp(original.x + dxPx / CURVE_CANVAS_WIDTH, leftBound, Math.max(leftBound, rightBound));
      if (!xPinned && clampDragX) newX = clampDragX(newX, original.x);
      working[index] = { ...original, x: newX, y: pixelToY(curveYToPixel(original.y) + dyPx) };
      return working;
    }

    setDraftPoints(shaped(working.map((p) => ({ ...p })), original.x));

    track(
      (ev) => {
        if (movedPast(ev, startClientX, startClientY)) moved = true;
        setDraftPoints(shaped(recompute(ev.clientX, ev.clientY).map((p) => ({ ...p })), original.x));
      },
      () => {
        setDraftPoints(null);
        if (!moved) {
          const removable = !isFirst && !(isLast && pinLast) && points.length > MIN_POINTS;
          if (shiftAtPress && removable) {
            const next = shaped(points.filter((_, i) => i !== index), original.x);
            if (next.length >= MIN_POINTS) onCommit(next);
          }
          return;
        }
        onCommit(shaped(working, original.x));
      }
    );
  }

  function beginSegmentDrag(e: React.PointerEvent, startX: number) {
    const segment = locateSegment(points, startX);
    if (!segment) return;
    e.stopPropagation();
    e.preventDefault();

    const startClientY = e.clientY;
    const startClientX = e.clientX;
    const working = points.map((p) => ({ ...p }));
    let moved = false;

    // Vertical travel bends; up always bows up.
    function recompute(clientY: number) {
      working[segment!.index] = {
        ...working[segment!.index],
        curve: bendTension(segment!.curve, segment!.y0, segment!.y1, clientY - startClientY),
      };
      return working;
    }

    track(
      (ev) => {
        if (movedPast(ev, startClientX, startClientY)) moved = true;
        setDraftPoints(shaped(recompute(ev.clientY).map((p) => ({ ...p })), startX));
      },
      () => {
        setDraftPoints(null);
        if (moved) onCommit(shaped(working, startX));
      }
    );
  }

  function beginAddPoint(e: React.PointerEvent, x: number, py: number) {
    const startClientX = e.clientX;
    const startClientY = e.clientY;
    let moved = false;

    track(
      (ev) => {
        if (movedPast(ev, startClientX, startClientY)) moved = true;
      },
      () => {
        if (moved || points.length >= MAX_POINTS) return;
        const next = shaped([...points, { x, y: pixelToY(py), curve: 0 }].sort((a, b) => a.x - b.x), x);
        if (next.length <= MAX_POINTS) onCommit(next);
      }
    );
  }

  function handleBackgroundPointerDown(e: React.PointerEvent<SVGSVGElement>) {
    e.preventDefault();
    const { x: px, y: py } = localCoords(e.clientX, e.clientY);
    const x = pixelToX(px);
    const value = wrap ? evaluateCurve(points, x) : evaluateOneShotCurve(points, x);

    if (Math.abs(py - curveYToPixel(value)) <= SEGMENT_HIT_TOLERANCE_PX) beginSegmentDrag(e, x);
    else beginAddPoint(e, x, py);
  }

  const gridLineFractions = Array.from({ length: gridDivisions - 1 }, (_, i) => (i + 1) / gridDivisions);

  return (
    <svg
      ref={svgRef}
      width="100%"
      height="100%"
      viewBox={`0 0 ${CURVE_CANVAS_WIDTH} ${CURVE_CANVAS_HEIGHT}`}
      preserveAspectRatio="none"
      className="nowheel curve-lfo-editor__canvas"
      onPointerDown={handleBackgroundPointerDown}
    >
      {gridLineFractions.map((f) => (
        <line key={`v${f}`} x1={f * CURVE_CANVAS_WIDTH} y1={0} x2={f * CURVE_CANVAS_WIDTH} y2={CURVE_CANVAS_HEIGHT} stroke={tokenColor("neutral-800")} strokeWidth={1} />
      ))}
      {gridLineFractions.map((f) => (
        <line key={`h${f}`} x1={0} y1={f * CURVE_CANVAS_HEIGHT} x2={CURVE_CANVAS_WIDTH} y2={f * CURVE_CANVAS_HEIGHT} stroke={tokenColor("neutral-800")} strokeWidth={1} />
      ))}
      <line x1={0} y1={MID} x2={CURVE_CANVAS_WIDTH} y2={MID} stroke={tokenColor("neutral-700")} strokeWidth={1} />

      {underlay}

      <path
        d={curvePathD(displayPoints, CURVE_CANVAS_WIDTH, CURVE_CANVAS_HEIGHT, CURVE_CANVAS_MARGIN, !wrap)}
        fill="none"
        stroke={color}
        strokeWidth={2}
      />

      {displayPoints.map((p, i) => (
        <circle
          key={i}
          cx={0}
          cy={0}
          r={POINT_RADIUS}
          transform={`translate(${p.x * CURVE_CANVAS_WIDTH} ${curveYToPixel(p.y)}) scale(${pointScaleX} ${pointScaleY})`}
          fill={color}
          stroke={tokenColor("neutral-950")}
          strokeWidth={1.5}
          className="curve-lfo-editor__point"
          onPointerDown={(e) => beginPointDrag(e, i)}
        />
      ))}

      {overlay}
    </svg>
  );
}
