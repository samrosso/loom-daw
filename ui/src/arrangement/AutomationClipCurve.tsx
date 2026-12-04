/**
 * The curve inside one automation clip, edited in place on the lane
 * (the removed spec 2026-11-05-arrangement-automation-design (git history)).
 *
 * - Double-click the curve area: a point there (time snapped, Alt for free).
 * - Drag a point: move it between its neighbours; the value reads out. Alt
 *   while dragging ignores the grid.
 * - Shift+click a point: delete it (the last one stays). While Shift is
 *   held a hovered point turns red (the timeline's --shift class).
 * - Ctrl+drag inside the clip: select a zone of points. Ctrl+click a point
 *   toggles it. Dragging a selected point moves the whole selection,
 *   Shift+click on one deletes all of it, Delete/Backspace too, Escape or
 *   a press elsewhere clears it. A Ctrl+click on the curve with no drag
 *   still toggles the clip in the timeline's selection (onCtrlClick).
 * - Drag a segment's small middle handle up or down: bend it (tension).
 *   Double-click the handle: straight again.
 * - Paint (the panel's Paint toggle, or Alt-drag on the clip): every grid
 *   cell the stroke crosses becomes a flat step at the cursor's value. An
 *   Alt+click with no drag is the timeline's clip split instead
 *   (onAltClick), so the clip gesture stays reachable through the curve. The
 *   cells are the point snap grid, aligned to the song, not the clip.
 *   While Paint is on, a full-size surface on the controls layer takes the
 *   whole clip, so the stroke never moves or resizes it.
 *
 * Points and handles draw on their own layer above the clip's resize
 * edges. Anything else falls through to the clip itself: drag to move,
 * edges to resize, Shift+click to delete, right-click for the clip menu. Edits preview through `onPreview`
 * and commit once on release through `onCommit`, so a drag is one undo step.
 */
import { useEffect, useRef, useState } from "react";
import type { ArrangementAutomationPoint, ArrangementClip } from "@/types";
import { beginGesture } from "@/arrangement/gesture";
import {
  addPoint,
  automationTensionShape,
  curvePath,
  deletePoint,
  deletePoints,
  movePoint,
  movePoints,
  paintStep,
  setPointTension,
} from "@/arrangement/automationMath";

// Room above and below the curve so a point at 0 or 1 stays grabbable.
const PAD_PX = 4;
const POINT_R = 3.5;
const HANDLE_R = 2.5;
const TENSION_DRAG_PX = 50;   // vertical travel for a full bend
const MIN_HANDLE_SEGMENT_PX = 14;

interface Props {
  clip: ArrangementClip;
  pxPerBeat: number;
  height: number;
  // Snaps a clip-relative offset in beats to the timeline grid.
  snapOffset: (offset: number) => number;
  // The paint cell size in song beats, the same grid snapOffset uses.
  paintGridBeats: number;
  // The panel's Paint toggle.
  paintActive: boolean;
  // Value fraction to the param's own readout ("-6.0 dB").
  formatValue: (fraction: number) => string;
  onPreview: (points: ArrangementAutomationPoint[]) => void;
  onCommit: (points: ArrangementAutomationPoint[]) => void;
  onCancel: () => void;
  // A Ctrl+click on the curve without a drag: the timeline's own
  // Ctrl+click clip toggle, which the point marquee otherwise shadows.
  onCtrlClick: () => void;
  // An Alt+click on the curve without a drag: the timeline's own Alt+click
  // clip split, which the Alt-drag paint stroke otherwise shadows.
  onAltClick: (clientX: number) => void;
}

const NO_SELECTION: ReadonlySet<number> = new Set<number>();

export function AutomationClipCurve({
  clip,
  pxPerBeat,
  height,
  snapOffset,
  paintGridBeats,
  paintActive,
  formatValue,
  onPreview,
  onCommit,
  onCancel,
  onCtrlClick,
  onAltClick,
}: Props) {
  const svgRef = useRef<SVGSVGElement>(null);
  const [readout, setReadout] = useState<{ x: number; y: number; text: string } | null>(null);
  // Selected point indices. Indices stay valid across a move (the order
  // never changes); anything that adds or removes points clears them.
  const [selected, setSelected] = useState<ReadonlySet<number>>(NO_SELECTION);
  const [marquee, setMarquee] = useState<{ x: number; y: number; w: number; h: number } | null>(null);

  const w = Math.max(2, clip.length * pxPerBeat);
  const inner = Math.max(1, height - 2 * PAD_PX);
  const xOf = (offset: number) => offset * pxPerBeat;
  const yOf = (value: number) => PAD_PX + (1 - value) * inner;
  const points = clip.points;

  // A change in point count (an add, a delete, an undo) invalidates indices.
  useEffect(() => setSelected(NO_SELECTION), [points.length]);

  // While points are selected: Delete/Backspace removes them, Escape or a
  // press outside this clip clears them. Window capture, so the timeline's
  // own Delete (which removes clips) never sees a key meant for points.
  const pointsRef = useRef(points);
  pointsRef.current = points;
  const commitRef = useRef(onCommit);
  commitRef.current = onCommit;
  useEffect(() => {
    if (selected.size === 0) return undefined;
    function onKey(e: KeyboardEvent) {
      const t = e.target as HTMLElement | null;
      if (t && (t.tagName === "INPUT" || t.tagName === "TEXTAREA" || t.tagName === "SELECT" || t.isContentEditable)) return;
      if (e.key === "Delete" || e.key === "Backspace") {
        e.preventDefault();
        e.stopPropagation();
        const next = deletePoints(pointsRef.current, selected);
        setSelected(NO_SELECTION);
        if (next !== pointsRef.current) commitRef.current(next);
      } else if (e.key === "Escape") {
        e.preventDefault();
        e.stopPropagation();
        setSelected(NO_SELECTION);
      }
    }
    function onDown(e: PointerEvent) {
      const clipEl = svgRef.current?.parentElement;
      if (clipEl && !clipEl.contains(e.target as Node)) setSelected(NO_SELECTION);
    }
    window.addEventListener("keydown", onKey, true);
    window.addEventListener("pointerdown", onDown, true);
    return () => {
      window.removeEventListener("keydown", onKey, true);
      window.removeEventListener("pointerdown", onDown, true);
    };
  }, [selected]);

  // Pointer position to (offset, value) inside this clip.
  function locate(clientX: number, clientY: number, free: boolean): { offset: number; value: number } {
    const rect = svgRef.current?.getBoundingClientRect();
    if (!rect) return { offset: 0, value: 0.5 };
    const raw = ((clientX - rect.left) / Math.max(1, rect.width)) * clip.length;
    const offset = Math.max(0, Math.min(clip.length, free ? raw : snapOffset(raw)));
    const value = Math.max(0, Math.min(1, 1 - (clientY - rect.top - PAD_PX) / inner));
    return { offset, value };
  }

  function dragPoint(e: React.PointerEvent, index: number, start: ArrangementAutomationPoint[]) {
    let next = start;
    const show = (pts: ArrangementAutomationPoint[]) => {
      const p = pts[index];
      setReadout({ x: xOf(p.offset), y: yOf(p.value), text: formatValue(p.value) });
    };
    show(start);
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const { offset, value } = locate(ev.clientX, ev.clientY, ev.altKey);
        next = movePoint(start, index, offset, value, clip.length);
        onPreview(next);
        show(next);
      },
      (dragged) => {
        setReadout(null);
        if (dragged) onCommit(next);
        else onCancel();
      }
    );
  }

  // Drags every selected point together; the pressed one snaps, the rest
  // follow by the same delta.
  function dragSelection(e: React.PointerEvent, index: number, start: ArrangementAutomationPoint[]) {
    const anchor = start[index];
    let next = start;
    const show = (pts: ArrangementAutomationPoint[]) => {
      const p = pts[index];
      setReadout({ x: xOf(p.offset), y: yOf(p.value), text: formatValue(p.value) });
    };
    show(start);
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const { offset, value } = locate(ev.clientX, ev.clientY, ev.altKey);
        next = movePoints(start, selected, offset - anchor.offset, value - anchor.value, clip.length);
        onPreview(next);
        show(next);
      },
      (dragged) => {
        setReadout(null);
        if (dragged) onCommit(next);
        else {
          onCancel();
          setSelected(new Set([index]));
        }
      }
    );
  }

  function onPointPointerDown(e: React.PointerEvent, index: number) {
    if (e.button !== 0) return;
    e.stopPropagation();
    e.preventDefault();
    if (e.shiftKey) {
      // Shift+click deletes: the whole selection when this point is in it.
      const next = selected.has(index) ? deletePoints(points, selected) : deletePoint(points, index);
      setSelected(NO_SELECTION);
      if (next !== points) onCommit(next);
      return;
    }
    if (e.ctrlKey || e.metaKey) {
      const toggled = new Set(selected);
      if (toggled.has(index)) toggled.delete(index);
      else toggled.add(index);
      setSelected(toggled);
      return;
    }
    if (selected.has(index) && selected.size > 1) {
      dragSelection(e, index, points);
      return;
    }
    if (!selected.has(index)) setSelected(NO_SELECTION);
    dragPoint(e, index, points);
  }

  // Ctrl+drag: a zone of points, replacing the selection. Without a drag
  // the press is the timeline's Ctrl+click clip toggle instead.
  function beginMarquee(e: React.PointerEvent) {
    e.stopPropagation();
    e.preventDefault();
    const rect = svgRef.current?.getBoundingClientRect();
    if (!rect) return;
    const x0 = e.clientX - rect.left;
    const y0 = e.clientY - rect.top;
    let hits: ReadonlySet<number> = NO_SELECTION;
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const x1 = ev.clientX - rect.left;
        const y1 = ev.clientY - rect.top;
        const box = { x: Math.min(x0, x1), y: Math.min(y0, y1), w: Math.abs(x1 - x0), h: Math.abs(y1 - y0) };
        setMarquee(box);
        const found = new Set<number>();
        points.forEach((p, i) => {
          const px = xOf(p.offset);
          const py = yOf(p.value);
          if (px >= box.x - POINT_R && px <= box.x + box.w + POINT_R && py >= box.y - POINT_R && py <= box.y + box.h + POINT_R)
            found.add(i);
        });
        hits = found;
        setSelected(found);
      },
      (dragged) => {
        setMarquee(null);
        if (!dragged) onCtrlClick();
        else setSelected(hits);
      }
    );
  }

  function onHandlePointerDown(e: React.PointerEvent, index: number) {
    if (e.button !== 0) return;
    e.stopPropagation();
    const a = points[index];
    const b = points[index + 1];
    if (!a || !b) return;
    // Up always bends the curve up, whichever way the segment goes.
    const direction = b.value >= a.value ? 1 : -1;
    const t0 = a.tension;
    let next = points;
    beginGesture(
      e,
      (_dx, dy) => {
        next = setPointTension(points, index, t0 - (dy / TENSION_DRAG_PX) * direction);
        onPreview(next);
      },
      (dragged) => {
        if (dragged) onCommit(next);
        else onCancel();
      }
    );
  }

  // A paint stroke. Cells skipped by a fast move are filled too, their
  // values interpolated along the way, so a quick swipe leaves no gaps. A
  // plain click paints its one cell. Commits once, on release.
  // `onClick` (Alt-drag only): a press with no drag is not a one-cell
  // stroke but the timeline's own Alt+click, the clip split.
  function beginPaint(e: React.PointerEvent, onClick?: () => void) {
    if (e.button !== 0 || paintGridBeats <= 0) return;
    e.stopPropagation();
    e.preventDefault();

    const g = paintGridBeats;
    const firstCell = Math.floor(clip.start / g + 1e-9);
    const lastCell = Math.max(firstCell, Math.ceil((clip.start + clip.length) / g - 1e-9) - 1);
    let working = points;
    let prevCell: number | null = null;
    let prevValue = 0;

    function paintTo(clientX: number, clientY: number) {
      const rect = svgRef.current?.getBoundingClientRect();
      if (!rect) return;
      const offset = ((clientX - rect.left) / Math.max(1, rect.width)) * clip.length;
      const cell = Math.max(firstCell, Math.min(lastCell, Math.floor((clip.start + offset) / g + 1e-9)));
      const value = Math.max(0, Math.min(1, 1 - (clientY - rect.top - PAD_PX) / inner));

      const from = prevCell ?? cell;
      const fromValue = prevCell === null ? value : prevValue;
      const span = Math.abs(cell - from);
      const dir = cell >= from ? 1 : -1;
      for (let k = 0; k <= span; k++) {
        const c = from + k * dir;
        const start = Math.max(0, c * g - clip.start);
        const end = Math.min(clip.length, (c + 1) * g - clip.start);
        const t = span === 0 ? 1 : k / span;
        const painted = paintStep(working, start, end, fromValue + (value - fromValue) * t, clip.length);
        if (painted) working = painted;
      }
      prevCell = cell;
      prevValue = value;

      onPreview(working);
      const mid = (Math.max(0, cell * g - clip.start) + Math.min(clip.length, (cell + 1) * g - clip.start)) / 2;
      setReadout({ x: xOf(mid), y: yOf(value), text: formatValue(value) });
    }

    paintTo(e.clientX, e.clientY);
    beginGesture(
      e,
      (_dx, _dy, ev) => paintTo(ev.clientX, ev.clientY),
      (dragged) => {
        setReadout(null);
        if (!dragged && onClick) {
          onCancel();
          onClick();
        } else onCommit(working);
      }
    );
  }

  // Alt-drag on the curve paints without the toggle (an Alt+click splits
  // the clip), Ctrl-drag selects a zone of points. Anything else falls
  // through to the clip: move, select, delete.
  function onCurvePointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    if (e.ctrlKey || e.metaKey) beginMarquee(e);
    else if (e.altKey) beginPaint(e, () => onAltClick(e.clientX));
  }

  function onCurveDoubleClick(e: React.MouseEvent) {
    e.stopPropagation();
    const { offset, value } = locate(e.clientX, e.clientY, e.altKey);
    const added = addPoint(points, offset, value);
    if (added) onCommit(added.points);
  }

  const line = curvePath(points, clip.length, w, inner);
  // curvePath draws in [0, inner]; shift it down by the top pad.
  const area = line ? `${line} L${w.toFixed(2)},${inner} L0,${inner} Z` : "";

  const handles = [];
  for (let i = 0; i + 1 < points.length; i++) {
    const a = points[i];
    const b = points[i + 1];
    if (a.value === b.value || xOf(b.offset) - xOf(a.offset) < MIN_HANDLE_SEGMENT_PX) continue;
    const mid = a.value + (b.value - a.value) * automationTensionShape(0.5, a.tension);
    handles.push(
      <circle
        key={`h${i}`}
        className="automation-curve__handle"
        cx={xOf((a.offset + b.offset) / 2)}
        cy={yOf(mid)}
        r={HANDLE_R}
        onPointerDown={(e) => onHandlePointerDown(e, i)}
        onDoubleClick={(e) => {
          e.stopPropagation();
          onCommit(setPointTension(points, i, 0));
        }}
      >
        <title>Drag up or down to bend, double-click to straighten</title>
      </circle>
    );
  }

  return (
    <>
      <svg
        ref={svgRef}
        className="automation-curve"
        width={w}
        height={height}
        viewBox={`0 0 ${w} ${height}`}
        onPointerDown={onCurvePointerDown}
        onDoubleClick={onCurveDoubleClick}
      >
        <g transform={`translate(0 ${PAD_PX})`}>
          {area && <path className="automation-curve__area" d={area} />}
          {line && <path className="automation-curve__line" d={line} />}
        </g>
      </svg>
      {/* Points and handles sit above the clip's resize edges, so a point
          on a clip border stays grabbable. Only the circles take the pointer. */}
      <svg
        className={`automation-curve automation-curve--controls${paintActive ? " automation-curve--paint" : ""}`}
        width={w}
        height={height}
        viewBox={`0 0 ${w} ${height}`}
      >
        {/* Paint mode: the brush surface covers the whole clip, edges
            included, and points and handles let the stroke through. */}
        {paintActive && (
          <rect
            className="automation-curve__paint-surface"
            x={0}
            y={0}
            width={w}
            height={height}
            onPointerDown={(e) => (e.button === 0 && (e.ctrlKey || e.metaKey) ? beginMarquee(e) : beginPaint(e))}
          />
        )}
        {marquee && (
          <rect className="automation-curve__marquee" x={marquee.x} y={marquee.y} width={marquee.w} height={marquee.h} />
        )}
        {handles}
        {points.map((p, i) => (
          <circle
            key={`p${i}`}
            className={`automation-curve__point${selected.has(i) ? " automation-curve__point--selected" : ""}`}
            cx={xOf(p.offset)}
            cy={yOf(p.value)}
            r={POINT_R}
            onPointerDown={(e) => onPointPointerDown(e, i)}
            onDoubleClick={(e) => e.stopPropagation()}
          >
            <title>{`${formatValue(p.value)}: drag to move, Shift+click to delete, Ctrl+click to select`}</title>
          </circle>
        ))}
      </svg>
      {readout && (
        <span
          className="automation-curve__readout"
          style={{ left: readout.x, top: Math.max(0, Math.min(height - 14, readout.y - 16)) }}
        >
          {readout.text}
        </span>
      )}
    </>
  );
}
