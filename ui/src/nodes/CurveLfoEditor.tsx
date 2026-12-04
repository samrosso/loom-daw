/**
 * CurveLfoEditor: the "Edit" button's canvas editor panel content
 * (CurveLfoNode.tsx opens it in EditorPanel.tsx's docked bottom panel).
 * Same underlying curve (data.curvePoints) and setCurveLfoPoints round trip
 * the compact node's own preview reads, but real direct manipulation instead
 * of a read-only visualizer, the same "compact node + a bigger panel for
 * real editing" split PianoRollEditor.tsx established.
 *
 * This file holds the panel's state, its gestures and the canvas. The rest
 * lives beside it:
 *  - curveLfoEditorMath.ts: coordinates, snapping, transforms, paint step,
 *    factory shapes (pure functions)
 *  - CurveLfoEditorMenus.tsx: the point and canvas context menus and the
 *    header's Curves dropdown
 *  - useCurveEditorView.ts: Grid/Snap/Snap Y/Link Ends/Paint, persisted on
 *    the node (NodeDescriptor.editorView)
 *  - useCurvePresets.ts: the user's curve library
 *  - CurveLfoEnvelopeOverlay.tsx: Delay/Rise drawn on the canvas
 *
 * Gestures, all on one SVG canvas (phase [0, 1) across the width, value
 * [-1, 1] across the height), modelled on the arrangement automation lanes
 * (arrangement/AutomationClipCurve.tsx), same bend math too:
 *  - double-click anywhere -> add a point there (sorted back into place by
 *    x); click empty space clears the selection; drag from empty space ->
 *    rubber-band select every point it touches (Ctrl unions with the
 *    existing selection, same convention AudioLoopEditor.tsx's own
 *    beginMarqueeSelect uses)
 *  - click a point -> select it; Ctrl-click toggles it into/out of the
 *    selection; Shift-click deletes it (the whole selection when it is
 *    part of one), as on an automation lane; the Delete key and a point's
 *    own right-click menu delete too
 *  - drag a point -> move it (and every other selected point along with
 *    it, if it's part of a multi-selection); Shift drags finer, Alt
 *    bypasses grid snap (the app-wide "free" modifier), Ctrl locks the
 *    drag to whichever axis is moving more
 *  - drag the curve LINE itself, between points, or its own small
 *    segment-midpoint handle dot up or down -> bends that segment (up
 *    always bows it up, curveLfoShared's bendTension); double-click the
 *    handle dot resets that one segment to linear
 *  - a point or bend drag shows its value in a small readout tag
 *  - right-click a point or empty canvas space for more actions
 *  - Paint (header toggle, or Alt-drag from empty space): the stroke writes
 *    a flat step into every grid cell it crosses, two points a step, at the
 *    cursor's value. See paintCell. Needs a grid.
 *
 * With the node's One Shot on, the canvas draws the curve as it plays:
 * flat holds instead of the closing segment, which also loses its bend
 * handle since it is never heard.
 *
 * All edits go through setCurveLfoPoints (ui/src/store.ts), which already
 * optimistically patches the store before the bridge round trip lands. The
 * only local state here is the currently-dragged gesture's live preview
 * (`draftPoints`, the whole working array: a curve edit can add or remove
 * points, changing every later index, so tracking the whole array during
 * one gesture is simpler than tracking one point's identity). Every
 * mutation commits once, on pointerup or on menu selection: one undo step
 * per gesture. Every commit funnels through `commitPoints`, the one place
 * Link Ends gets enforced, so no mutation path can forget it.
 *
 * `curveClipboard` below is a plain module-level variable, not React state
 * or a ref: EditorPanel.tsx keys this whole component by node id, so a ref
 * would reset the instant the user switches which node's curve they're
 * editing. A module variable survives that remount and lets copy/paste
 * cross between two different CurveLfo nodes.
 */
import { useEffect, useMemo, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import { useLiveEffect } from "@/live/useLive";
import {
  evaluateCurve,
  evaluateOneShotCurve,
  locateSegment,
  bendTension,
  bowTension,
  curveAreaD,
  curvePathD,
  DEFAULT_CURVE,
  MAX_POINTS,
  MIN_POINTS,
} from "@/nodes/curveLfoShared";
import {
  clamp,
  clampNeighborX,
  divisionsForGrid,
  formatBendReadout,
  formatPointReadout,
  GRID_DIVISION_OPTIONS,
  gridLineFractionsFor,
  HEIGHT,
  MARGIN,
  MID,
  paintCell,
  pixelToPhase,
  pixelToY,
  POINT_X_EPSILON,
  segmentMidpoint,
  signed,
  snapPhase,
  snapValue,
  WIDTH,
  withLinkedEndpoints,
  yToPixel,
} from "@/nodes/curveLfoEditorMath";
import { envelopeCyclesOf, ONE_SHOT_PARAM_ID, outputStageOf, PHASE_OFFSET_PARAM_ID } from "@/nodes/curveLfoParams";
import { CanvasMenu, CurvePresetsDropdown, PointMenu } from "@/nodes/CurveLfoEditorMenus";
import { CurveLfoEnvelopeOverlay, envelopeCaption, hasEnvelope } from "@/nodes/CurveLfoEnvelopeOverlay";
import { useCurveEditorView } from "@/nodes/useCurveEditorView";
import { nextCurvePresetName, useCurvePresets } from "@/nodes/useCurvePresets";
import { chipButtonClass } from "@/lib/buttonStyles";
import { Select } from "@/lib/Select";
import { DockHeader, DockFieldLabel, DockSeparator } from "@/dock/dockSlots";
import { Root as CtxRoot, Trigger as CtxTrigger } from "@/ContextMenu";
import type { CurveLfoPoint } from "@/types";
import { tokenColor } from "@/live/overlay/slotStyle";

const POINT_RADIUS = 5;
const HANDLE_RADIUS = 3.5; // segment-midpoint tension handle, smaller than a point, like the lanes
const MIN_HANDLE_SEGMENT_PX = 18; // no handle on a segment too narrow to grab it, same rule as the lanes
const SEGMENT_HIT_TOLERANCE_PX = 16; // vertical distance from the drawn curve that still counts as "grabbing the line"
const MOVE_THRESHOLD_PX = 3; // same "did this gesture actually move" threshold PianoRollEditor's own drags use
const SELECT_HIT_RADIUS_PX = 10; // marquee hit padding around a point's own POINT_RADIUS

const NUDGE_X = 0.01; // fallback arrow-key x-nudge when snap is off or the grid is "Off"
const NUDGE_Y = 0.05;

function isTypingInField(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) return false;
  const tag = target.tagName;
  return tag === "INPUT" || tag === "SELECT" || tag === "TEXTAREA" || target.isContentEditable;
}

type CurveClipboard = { kind: "selection" | "whole"; points: CurveLfoPoint[] };
let curveClipboard: CurveClipboard | null = null;

export function CurveLfoEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const setCurveLfoPoints = useGraphStore((s) => s.setCurveLfoPoints);
  const params = node?.data.params ?? [];
  const points = node?.data.curvePoints && node.data.curvePoints.length > 0 ? node.data.curvePoints : DEFAULT_CURVE;
  const oneShot = (params.find((p) => p.id === ONE_SHOT_PARAM_ID)?.value ?? 0) >= 0.5;
  const phaseOffset = params.find((p) => p.id === PHASE_OFFSET_PARAM_ID)?.value ?? 0;
  const { unipolar } = outputStageOf(params);
  const { delay: envDelay, rise: envRise } = envelopeCyclesOf(params);
  const envelope = useMemo(() => ({ delay: envDelay, rise: envRise }), [envDelay, envRise]);

  const [view, updateView] = useCurveEditorView(nodeId);
  const divisions = divisionsForGrid(view.grid);
  const snapEnabled = view.snap;
  const snapY = view.snapY;
  // A seamless loop needs the last point's y to match point 0's exactly.
  // Every commit path funnels through commitPoints/withLinkedEndpoints, so
  // toggling this never touches each mutation site.
  const linkEndpoints = view.linkEnds;
  // Paint needs a grid: there are no cells to paint with it Off.
  const paintActive = view.paint && divisions > 0;

  const { presets, save: saveCurve, remove: removeCurve } = useCurvePresets();

  const [draftPoints, setDraftPoints] = useState<CurveLfoPoint[] | null>(null);
  const displayPoints = draftPoints ?? points;
  // The drawn curve only changes with the points, not with the ~30Hz phase.
  const curveD = useMemo(
    () => curvePathD(displayPoints, WIDTH, HEIGHT, MARGIN, oneShot),
    [displayPoints, oneShot]
  );
  const areaD = useMemo(() => curveAreaD(curveD, WIDTH, HEIGHT), [curveD]);
  // The playhead moves by attribute writes from the live store, never by a
  // React render: this panel is far too heavy to re-render on every tick.
  const playheadRef = useRef<SVGLineElement>(null);
  useLiveEffect("curveLfoPhases", nodeId, (phase) => {
    const el = playheadRef.current;
    if (el === null) return;
    const x = String(clamp(phase ?? 0, 0, 1) * WIDTH);
    el.setAttribute("x1", x);
    el.setAttribute("x2", x);
  });
  const [selectedIndices, setSelectedIndices] = useState<Set<number>>(new Set());
  const [marqueeRect, setMarqueeRect] = useState<{ x: number; y: number; width: number; height: number } | null>(
    null
  );
  const [menuTarget, setMenuTarget] = useState<{ type: "point"; index: number } | { type: "canvas" } | null>(null);
  // The value tag shown next to a point or bend handle while it is dragged,
  // in viewBox units.
  const [readout, setReadout] = useState<{ x: number; y: number; text: string } | null>(null);

  const svgRef = useRef<SVGSVGElement>(null);
  const panelRef = useRef<HTMLDivElement>(null);
  // Lets an unmount mid-drag (panel closed, or switched to a different node,
  // EditorPanel.tsx keys this component by node id) tear down the
  // still-live window listeners instead of leaking them, same precedent
  // PianoRollEditor's own dragCleanupRef sets.
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  // The canvas fills whatever space EditorPanel gives it, an aspect ratio
  // that essentially never matches the WIDTH:HEIGHT viewBox. With
  // preserveAspectRatio="none" (deliberate: fill, not letterbox) the
  // browser scales x and y by different factors, so a <circle> renders as
  // an ellipse. Tracking the rendered size lets each point's own transform
  // apply the inverse per-axis scale, cancelling the stretch for that one
  // element without touching the curve/grid, which are fine to stretch.
  const [renderedSize, setRenderedSize] = useState({ width: WIDTH, height: HEIGHT });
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
  const pointScaleX = WIDTH / renderedSize.width;
  const pointScaleY = HEIGHT / renderedSize.height;

  function grabPanelFocus() {
    // Any pointerdown inside the panel focuses its own container (capture
    // phase, before a click on the grid <select> takes focus), which lets
    // handleKeyDown receive Delete/arrows/Ctrl+C/V/A: none of the canvas's
    // SVG children are natively focusable. Same idiom as AudioLoopEditor.
    panelRef.current?.focus();
  }

  function commitPoints(next: CurveLfoPoint[], linked = linkEndpoints) {
    void setCurveLfoPoints(nodeId, withLinkedEndpoints(next, linked));
  }

  function replaceCurve(next: CurveLfoPoint[]) {
    commitPoints(next);
    setSelectedIndices(new Set());
  }

  function localCoords(clientX: number, clientY: number): { x: number; y: number } {
    const rect = svgRef.current?.getBoundingClientRect();
    if (!rect) return { x: 0, y: 0 };
    return {
      x: (clientX - rect.left) * (WIDTH / rect.width),
      y: (clientY - rect.top) * (HEIGHT / rect.height),
    };
  }

  function setSegmentCurveForSet(idxSet: Set<number>, value: number) {
    const v = clamp(value, -1, 1);
    commitPoints(points.map((pt, i) => (idxSet.has(i) ? { ...pt, curve: v } : pt)));
  }
  function setSegmentCurve(idx: number, value: number) {
    setSegmentCurveForSet(new Set([idx]), value);
  }
  // "Curve Up/Down": the tension that bows each segment up (or down),
  // whichever way it runs.
  function bowSegmentsForSet(idxSet: Set<number>, amount: number) {
    commitPoints(
      points.map((pt, i) => {
        if (!idxSet.has(i)) return pt;
        const next = points[(i + 1) % points.length];
        return { ...pt, curve: clamp(bowTension(pt.y, next.y, amount), -1, 1) };
      })
    );
  }

  function deleteIndices(idxSet: Set<number>) {
    const toDelete = new Set([...idxSet].filter((i) => i !== 0)); // point 0 can never be deleted
    if (toDelete.size === 0) return;
    const remaining = points.filter((_, i) => !toDelete.has(i));
    if (remaining.length < MIN_POINTS) return;
    commitPoints(remaining);
    setSelectedIndices(new Set());
  }

  function copyIndices(idxSet: Set<number>) {
    if (idxSet.size === 0) return;
    curveClipboard = { kind: "selection", points: [...idxSet].sort((a, b) => a - b).map((i) => ({ ...points[i] })) };
  }
  function copyWholeCurve() {
    curveClipboard = { kind: "whole", points: points.map((p) => ({ ...p })) };
  }
  function pasteClipboard() {
    const clip = curveClipboard;
    if (!clip || clip.points.length === 0) return;
    if (clip.kind === "whole") {
      replaceCurve(clip.points.map((p) => ({ ...p })));
      return;
    }
    // Selection paste: offset by one grid step (or a small fixed phase
    // when the grid is Off), same "stamp forward" precedent
    // AudioLoopEditor's own pasteClipboard uses.
    const offset = divisions > 0 ? 1 / divisions : 0.05;
    const room = MAX_POINTS - points.length;
    if (room <= 0) return;
    const toAdd = clip.points.slice(0, room).map((p) => ({
      ...p,
      x: clamp(p.x + offset, POINT_X_EPSILON, 1 - POINT_X_EPSILON),
    }));
    const merged = [...points, ...toAdd].sort((a, b) => a.x - b.x);
    commitPoints(merged);
    const addedXs = new Set(toAdd.map((p) => p.x));
    setSelectedIndices(new Set(merged.map((p, i) => (addedXs.has(p.x) ? i : -1)).filter((i) => i >= 0)));
    curveClipboard = { kind: "selection", points: toAdd.map((p) => ({ ...p })) };
  }

  function scaleSelectionY(factor: number) {
    if (selectedIndices.size < 2) return;
    const idxs = [...selectedIndices];
    const meanY = idxs.reduce((sum, i) => sum + points[i].y, 0) / idxs.length;
    commitPoints(
      points.map((p, i) => (selectedIndices.has(i) ? { ...p, y: clamp(meanY + (p.y - meanY) * factor, -1, 1) } : p))
    );
  }

  function nudgeSelection(dxPhase: number, dyValue: number) {
    if (selectedIndices.size === 0) return;
    commitPoints(
      points.map((p, i) => {
        if (!selectedIndices.has(i)) return p;
        const newX = i === 0 ? 0 : clampNeighborX(points, i, p.x + dxPhase);
        return { ...p, x: newX, y: clamp(p.y + dyValue, -1, 1) };
      })
    );
  }

  function selectAll() {
    setSelectedIndices(new Set(points.map((_, i) => i)));
  }

  function handleLinkEndpointsChange(next: boolean) {
    updateView({ linkEnds: next });
    // The store's view updates asynchronously, so the first sync after
    // turning it on passes the new value explicitly.
    if (next) commitPoints(points, true);
  }

  function handleKeyDown(e: React.KeyboardEvent<HTMLDivElement>) {
    if (isTypingInField(e.target)) return; // let the Grid dropdown behave normally

    // Every handled key stops here, as in AudioLoopEditor: React Flow's
    // document-level Delete would remove the selected nodes, and
    // Canvas.tsx's window-level Ctrl+C/V/A/Escape would copy, paste or
    // select nodes behind this panel.
    const take = () => {
      e.preventDefault();
      e.stopPropagation();
    };
    if (e.key === "Delete" || e.key === "Backspace") {
      if (selectedIndices.size === 0) return;
      take();
      deleteIndices(selectedIndices);
    } else if (e.key === "ArrowLeft" || e.key === "ArrowRight") {
      if (selectedIndices.size === 0) return;
      take();
      const base = snapEnabled && divisions > 0 ? 1 / divisions : NUDGE_X;
      nudgeSelection((e.shiftKey ? base / 5 : base) * (e.key === "ArrowLeft" ? -1 : 1), 0);
    } else if (e.key === "ArrowUp" || e.key === "ArrowDown") {
      if (selectedIndices.size === 0) return;
      take();
      const base = snapY && divisions > 0 ? 2 / divisions : NUDGE_Y;
      nudgeSelection(0, (e.shiftKey ? base / 5 : base) * (e.key === "ArrowUp" ? 1 : -1));
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "c") {
      take();
      if (selectedIndices.size > 0) copyIndices(selectedIndices);
      else copyWholeCurve();
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "v") {
      if (!curveClipboard) return;
      take();
      pasteClipboard();
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "a") {
      take();
      selectAll();
    } else if (e.key === "Escape") {
      if (selectedIndices.size === 0) return;
      take();
      setSelectedIndices(new Set());
    }
  }

  function beginPointDrag(e: React.PointerEvent, clickedIndex: number) {
    if (e.button !== 0) return; // right-click opens the point's own context menu instead
    e.stopPropagation();
    e.preventDefault();

    // Deciding the drag SET requires deciding selection FIRST, resolved
    // synchronously here so this same gesture can read the result back.
    // Shift+click deletes, like a Shift+click on an automation point: the
    // whole selection when this point is in it, else this point alone.
    if (e.shiftKey) {
      deleteIndices(selectedIndices.has(clickedIndex) ? selectedIndices : new Set([clickedIndex]));
      return;
    }
    // Same three-way shape AudioLoopEditor's own beginClipDrag uses:
    // Ctrl toggles membership and drags whatever that leaves;
    // grabbing an already-multi-selected point drags the whole group;
    // grabbing anything else replaces the selection with just that point.
    const additive = e.ctrlKey || e.metaKey;
    let dragIndices: number[];
    if (additive) {
      const next = new Set(selectedIndices);
      if (next.has(clickedIndex)) next.delete(clickedIndex);
      else next.add(clickedIndex);
      setSelectedIndices(next);
      dragIndices = next.has(clickedIndex) ? [...next] : [clickedIndex];
    } else if (selectedIndices.has(clickedIndex) && selectedIndices.size > 1) {
      dragIndices = [...selectedIndices];
    } else {
      dragIndices = [clickedIndex];
      setSelectedIndices(new Set([clickedIndex]));
    }

    const startClientX = e.clientX;
    const startClientY = e.clientY;
    const working = points.map((p) => ({ ...p }));
    const lastIndex = working.length - 1;
    const dragSet = new Set(dragIndices);
    const originals = new Map(dragIndices.map((i) => [i, { ...points[i] }]));

    // A shared x-delta bound for the WHOLE group: for each dragged point,
    // whichever immediate neighbour ISN'T also being dragged constrains how
    // far the group can shift. Mirrors AudioLoopEditor's beginClipDrag.
    // Point 0 is pinned to x=0 even when it IS in dragSet, so a point next
    // to it always treats it as a fixed neighbour.
    let minDx = -Infinity;
    let maxDx = Infinity;
    for (const i of dragIndices) {
      if (i === 0) continue; // pinned, contributes no x bound of its own
      if (i - 1 === 0 || !dragSet.has(i - 1)) minDx = Math.max(minDx, working[i - 1].x + POINT_X_EPSILON - working[i].x);
      if (i + 1 > lastIndex || !dragSet.has(i + 1)) {
        const bound = i + 1 > lastIndex ? 1 - POINT_X_EPSILON : working[i + 1].x - POINT_X_EPSILON;
        maxDx = Math.min(maxDx, bound - working[i].x);
      }
    }
    if (minDx > maxDx) {
      const mid = (minDx + maxDx) / 2;
      minDx = mid;
      maxDx = mid;
    }

    let moved = false;
    setDraftPoints(working.map((p) => ({ ...p })));
    const showReadout = (pts: CurveLfoPoint[]) => {
      const p = pts[clickedIndex];
      if (p) setReadout({ x: p.x * WIDTH, y: yToPixel(p.y), text: formatPointReadout(p) });
    };
    showReadout(working);

    // Snap/axis-lock/fine-drag all key off the point under the cursor (the
    // anchor); every other dragged point follows at the SAME delta, so the
    // group keeps its own spacing.
    function recompute(clientX: number, clientY: number, fine: boolean, axisLock: boolean, bypassSnap: boolean) {
      const rect = svgRef.current?.getBoundingClientRect();
      if (!rect) return working;
      const rawDxPx = (clientX - startClientX) * (WIDTH / rect.width);
      const rawDyPx = (clientY - startClientY) * (HEIGHT / rect.height);
      const scale = fine ? 0.2 : 1;
      let dxPx = rawDxPx * scale;
      let dyPx = rawDyPx * scale;
      if (axisLock) {
        if (Math.abs(rawDxPx) >= Math.abs(rawDyPx)) dyPx = 0;
        else dxPx = 0;
      }

      const anchorOriginal = originals.get(clickedIndex) ?? points[clickedIndex];
      let dxPhase = clickedIndex === 0 ? 0 : clamp(dxPx / WIDTH, minDx, maxDx);
      if (snapEnabled && !bypassSnap && divisions > 0 && clickedIndex !== 0) {
        const snappedAnchorX = snapPhase(clamp(anchorOriginal.x + dxPhase, 0, 1 - POINT_X_EPSILON), divisions);
        dxPhase = clamp(snappedAnchorX - anchorOriginal.x, minDx, maxDx);
      }

      const anchorNewYRaw = pixelToY(yToPixel(anchorOriginal.y) + dyPx);
      let dyValue = anchorNewYRaw - anchorOriginal.y;
      if (snapY && !bypassSnap && divisions > 0) {
        dyValue = snapValue(anchorNewYRaw, divisions) - anchorOriginal.y;
      }

      let touchedEndpointY: number | null = null;
      for (const i of dragIndices) {
        const original = originals.get(i) ?? points[i];
        const newX = i === 0 ? 0 : original.x + dxPhase;
        const newY = clamp(original.y + dyValue, -1, 1);
        working[i] = { ...original, x: newX, y: newY };
        if (linkEndpoints && (i === 0 || i === lastIndex)) touchedEndpointY = newY;
      }
      if (linkEndpoints && touchedEndpointY !== null) {
        if (!dragSet.has(0)) working[0] = { ...working[0], y: touchedEndpointY };
        if (!dragSet.has(lastIndex)) working[lastIndex] = { ...working[lastIndex], y: touchedEndpointY };
      }
      return working;
    }

    function onMove(ev: PointerEvent) {
      if (Math.abs(ev.clientX - startClientX) > MOVE_THRESHOLD_PX || Math.abs(ev.clientY - startClientY) > MOVE_THRESHOLD_PX)
        moved = true;
      const next = recompute(ev.clientX, ev.clientY, ev.shiftKey, ev.ctrlKey || ev.metaKey, ev.altKey);
      setDraftPoints(next.map((p) => ({ ...p })));
      showReadout(next);
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setDraftPoints(null);
      setReadout(null);
      // A plain click (no real movement) only ever changes selection,
      // which the pointerdown branch above already applied.
      if (moved) commitPoints(working);
    }

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  // Bends one segment by vertical travel, like an automation lane's handle:
  // up always bows it up. Shift drags finer.
  function beginSegmentDrag(e: React.PointerEvent, startPhase: number) {
    if (e.button !== 0) return; // right-click falls through to the canvas context menu
    const located = locateSegment(points, startPhase);
    if (!located) return;
    const segment = located; // narrowed copy, TS narrowing doesn't cross into the closures below
    e.stopPropagation();
    e.preventDefault();

    const startClientY = e.clientY;
    const startClientX = e.clientX;
    const working = points.map((p) => ({ ...p }));
    let moved = false;

    const showReadout = (pts: CurveLfoPoint[]) => {
      const mid = segmentMidpoint(pts, segment.index);
      setReadout({ x: mid.phase * WIDTH, y: yToPixel(mid.value), text: formatBendReadout(pts[segment.index].curve) });
    };
    showReadout(working);

    function onMove(ev: PointerEvent) {
      if (Math.abs(ev.clientY - startClientY) > MOVE_THRESHOLD_PX || Math.abs(ev.clientX - startClientX) > MOVE_THRESHOLD_PX)
        moved = true;
      const dy = (ev.clientY - startClientY) * (ev.shiftKey ? 0.2 : 1);
      working[segment.index] = {
        ...working[segment.index],
        curve: bendTension(segment.curve, segment.y0, segment.y1, dy),
      };
      const next = working.map((p) => ({ ...p }));
      setDraftPoints(next);
      showReadout(next);
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setDraftPoints(null);
      setReadout(null);
      // A plain click on the line with no real movement is a no-op.
      if (moved) commitPoints(working);
    }

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  // Empty-space gesture: a plain click clears the selection; a real drag
  // rubber-band selects every point it touches, same click-vs-drag fork
  // AudioLoopEditor's own beginMarqueeSelect uses. Adding a point is a
  // double-click, like the automation lanes (addPointAt below).
  function beginMarquee(e: React.PointerEvent) {
    if (e.button !== 0) return;
    const startClientX = e.clientX;
    const startClientY = e.clientY;
    const additive = e.ctrlKey || e.metaKey;
    let moved = false;
    let box = { x: 0, y: 0, width: 0, height: 0 };

    function recomputeBox(clientX: number, clientY: number) {
      // `moved` uses raw CLIENT pixels (a real on-screen jitter threshold);
      // the box itself uses local SVG space, where the points live.
      if (Math.abs(clientX - startClientX) > MOVE_THRESHOLD_PX || Math.abs(clientY - startClientY) > MOVE_THRESHOLD_PX)
        moved = true;
      const local = localCoords(clientX, clientY);
      const start = localCoords(startClientX, startClientY);
      box = {
        x: Math.min(start.x, local.x),
        y: Math.min(start.y, local.y),
        width: Math.abs(local.x - start.x),
        height: Math.abs(local.y - start.y),
      };
    }

    function onMove(ev: PointerEvent) {
      recomputeBox(ev.clientX, ev.clientY);
      setMarqueeRect(box);
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setMarqueeRect(null);
      if (!moved) {
        if (!additive) setSelectedIndices(new Set());
        return;
      }
      const hits = new Set<number>();
      points.forEach((p, i) => {
        const cx = p.x * WIDTH;
        const cy = yToPixel(p.y);
        if (cx + SELECT_HIT_RADIUS_PX < box.x || cx - SELECT_HIT_RADIUS_PX > box.x + box.width) return;
        if (cy + SELECT_HIT_RADIUS_PX < box.y || cy - SELECT_HIT_RADIUS_PX > box.y + box.height) return;
        hits.add(i);
      });
      setSelectedIndices((prev) => (additive ? new Set([...prev, ...hits]) : hits));
    }

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  // Paint stroke: every grid cell the cursor crosses becomes a flat step
  // at the cursor's value (snapped when Snap Y is on). Cells skipped by a
  // fast move are filled in, their values interpolated along the way, so a
  // quick swipe leaves no gaps. Commits once, on pointerup.
  function beginPaint(e: React.PointerEvent) {
    if (divisions <= 0) return;
    e.stopPropagation();
    e.preventDefault();
    setSelectedIndices(new Set()); // indices shift under a stroke

    const cellCount = Math.ceil(divisions - 1e-9);
    let working = points.map((p) => ({ ...p }));
    let lastCell: number | null = null;
    let lastValue = 0;

    function paintTo(clientX: number, clientY: number) {
      const { x, y } = localCoords(clientX, clientY);
      const cell = clamp(Math.floor(clamp(x / WIDTH, 0, 0.999999) * divisions), 0, cellCount - 1);
      const raw = pixelToY(y);
      const value = snapY && snapEnabled ? snapValue(raw, divisions) : raw;

      const from = lastCell ?? cell;
      const fromValue = lastCell === null ? value : lastValue;
      const span = Math.abs(cell - from);
      const dir = cell >= from ? 1 : -1;
      for (let k = 0; k <= span; k++) {
        const t = span === 0 ? 1 : k / span;
        const painted = paintCell(working, from + k * dir, divisions, fromValue + (value - fromValue) * t);
        if (painted) working = painted;
      }
      lastCell = cell;
      lastValue = value;

      setDraftPoints(working.map((p) => ({ ...p })));
      setReadout({ x: ((cell + 0.5) / divisions) * WIDTH, y: yToPixel(value), text: signed(value) });
    }

    function onMove(ev: PointerEvent) {
      paintTo(ev.clientX, ev.clientY);
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setDraftPoints(null);
      setReadout(null);
      commitPoints(working);
    }

    paintTo(e.clientX, e.clientY);
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  function handleBackgroundPointerDown(e: React.PointerEvent<SVGSVGElement>) {
    if (e.button !== 0) return; // right-click opens the canvas context menu instead (via onContextMenu below)
    e.preventDefault();
    if (paintActive || (e.altKey && divisions > 0)) {
      beginPaint(e);
      return;
    }
    const { x: px, y: py } = localCoords(e.clientX, e.clientY);
    const phase = pixelToPhase(px);
    // In One Shot the holds before the first and after the last point are
    // not segments, so there is nothing there to bend.
    const inHold = oneShot && (phase < points[0].x || phase > points[points.length - 1].x);
    const curvePy = yToPixel(oneShot ? evaluateOneShotCurve(points, phase) : evaluateCurve(points, phase));

    if (!inHold && Math.abs(py - curvePy) <= SEGMENT_HIT_TOLERANCE_PX) beginSegmentDrag(e, phase);
    else beginMarquee(e);
  }

  // Double-click: a new point there, snapped to the grid unless Alt is
  // held. It inherits the tension of the segment it splits, as on an
  // automation lane, and is selected so the arrows can nudge it.
  function addPointAt(e: React.MouseEvent<SVGSVGElement>) {
    if (e.button !== 0 || paintActive || points.length >= MAX_POINTS) return;
    const bypassSnap = e.altKey;
    const { x: px, y: py } = localCoords(e.clientX, e.clientY);
    const phase = pixelToPhase(px);
    const snappedPhase = snapEnabled && !bypassSnap && divisions > 0 ? snapPhase(phase, divisions) : phase;
    const x = clamp(snappedPhase, POINT_X_EPSILON, 1 - POINT_X_EPSILON);
    if (points.some((p) => Math.abs(p.x - x) < POINT_X_EPSILON)) return;
    const rawY = pixelToY(py);
    const y = snapY && snapEnabled && !bypassSnap && divisions > 0 ? snapValue(rawY, divisions) : rawY;
    const split = locateSegment(points, x);
    const next = [...points, { x, y, curve: split?.curve ?? 0 }].sort((a, b) => a.x - b.x);
    commitPoints(next);
    setSelectedIndices(new Set([next.findIndex((p) => p.x === x)]));
  }

  const gridLineFractions = gridLineFractionsFor(divisions);
  const showEnvelope = hasEnvelope(envelope);

  return (
    <div
      ref={panelRef}
      tabIndex={-1}
      onPointerDownCapture={grabPanelFocus}
      onKeyDown={handleKeyDown}
      className="curve-lfo-editor"
    >
      <DockHeader
        meta={
          <span>
            {displayPoints.length} {displayPoints.length === 1 ? "point" : "points"}
          </span>
        }
        tools={
          <>
            <DockFieldLabel>Grid</DockFieldLabel>
            <Select
              className="curve-lfo-editor__grid-select"
              options={GRID_DIVISION_OPTIONS.map((o, i) => ({ value: i, label: o.label }))}
              value={Math.max(0, GRID_DIVISION_OPTIONS.findIndex((o) => o.label === view.grid))}
              onChange={(i) => updateView({ grid: GRID_DIVISION_OPTIONS[i].label })}
            />
            <button
              type="button"
              aria-pressed={snapEnabled}
              disabled={divisions <= 0}
              onClick={() => updateView({ snap: !snapEnabled })}
              className={chipButtonClass(snapEnabled && divisions > 0 ? "selected" : "neutral")}
              title="Snap points to the grid while dragging or adding. Hold Alt to bypass mid-drag"
            >
              Snap
            </button>
            <button
              type="button"
              aria-pressed={snapY}
              disabled={!snapEnabled || divisions <= 0}
              onClick={() => updateView({ snapY: !snapY })}
              className={chipButtonClass(snapY && snapEnabled && divisions > 0 ? "selected" : "neutral")}
              title="Also snap a point's Y value to the grid"
            >
              Snap Y
            </button>
            <button
              type="button"
              aria-pressed={linkEndpoints}
              onClick={() => handleLinkEndpointsChange(!linkEndpoints)}
              className={chipButtonClass(linkEndpoints ? "selected" : "neutral")}
              title="Keep the last point's value matched to the first, guaranteeing a seamless loop"
            >
              Link Ends
            </button>
            <button
              type="button"
              aria-pressed={view.paint}
              disabled={divisions <= 0}
              onClick={() => updateView({ paint: !view.paint })}
              className={chipButtonClass(view.paint && divisions > 0 ? "selected" : "neutral")}
              title="Drag to paint a flat step into each grid cell. Alt-drag paints without this on"
            >
              Paint
            </button>
            <DockSeparator />
            <CurvePresetsDropdown
              presets={presets}
              defaultName={nextCurvePresetName(presets)}
              onSave={(name) => saveCurve(name, points)}
              onLoad={replaceCurve}
              onDelete={(path) => void removeCurve(path)}
            />
          </>
        }
      />

      <div className="curve-lfo-editor__canvas-wrap">
        <CtxRoot onOpenChange={(open) => !open && setMenuTarget(null)}>
          <CtxTrigger asChild>
            <svg
              ref={svgRef}
              width="100%"
              height="100%"
              viewBox={`0 0 ${WIDTH} ${HEIGHT}`}
              preserveAspectRatio="none"
              className={`nowheel curve-lfo-editor__canvas${paintActive ? " curve-lfo-editor__canvas--paint" : ""}`}
              onPointerDown={handleBackgroundPointerDown}
              onDoubleClick={addPointAt}
              onContextMenu={(e) => {
                if (e.target === e.currentTarget) setMenuTarget({ type: "canvas" });
              }}
            >
              {gridLineFractions.map((f) => (
                <line
                  key={`v${f}`}
                  x1={f * WIDTH}
                  y1={0}
                  x2={f * WIDTH}
                  y2={HEIGHT}
                  stroke={tokenColor("neutral-800")}
                  strokeWidth={1}
                  style={{ pointerEvents: "none" }}
                />
              ))}
              {gridLineFractions.map((f) => (
                <line
                  key={`h${f}`}
                  x1={0}
                  y1={f * HEIGHT}
                  x2={WIDTH}
                  y2={f * HEIGHT}
                  stroke={tokenColor("neutral-800")}
                  strokeWidth={1}
                  style={{ pointerEvents: "none" }}
                />
              ))}
              <line x1={0} y1={MID} x2={WIDTH} y2={MID} stroke={tokenColor("neutral-700")} strokeWidth={1} style={{ pointerEvents: "none" }} />

              {showEnvelope && (
                <CurveLfoEnvelopeOverlay
                  points={displayPoints}
                  env={envelope}
                  oneShot={oneShot}
                  unipolar={unipolar}
                  phaseOffset={phaseOffset}
                />
              )}

              <path d={areaD} className="curve-lfo-editor__area" />
              <path d={curveD} className="curve-lfo-editor__line" />

              <line
                ref={playheadRef}
                x1={0}
                y1={0}
                x2={0}
                y2={HEIGHT}
                stroke={tokenColor("neutral-100")}
                strokeWidth={1.5}
                opacity={0.7}
                style={{ pointerEvents: "none" }}
              />

              {displayPoints.map((p, i) => {
                // Like the lanes: no handle where there is nothing to bend
                // (a flat segment) or no room to grab it. One Shot never
                // plays the closing segment, so it has no handle either.
                if (oneShot && i === displayPoints.length - 1) return null;
                const next = displayPoints[(i + 1) % displayPoints.length];
                const span = (i === displayPoints.length - 1 ? next.x + 1 : next.x) - p.x;
                if (p.y === next.y || span * renderedSize.width < MIN_HANDLE_SEGMENT_PX) return null;
                const { phase: midPhase, value: midValue } = segmentMidpoint(displayPoints, i);
                return (
                  <circle
                    key={`hd-${i}`}
                    cx={0}
                    cy={0}
                    r={HANDLE_RADIUS}
                    transform={`translate(${midPhase * WIDTH} ${yToPixel(midValue)}) scale(${pointScaleX} ${pointScaleY})`}
                    className="curve-lfo-editor__handle"
                    onPointerDown={(e) => beginSegmentDrag(e, midPhase)}
                    onDoubleClick={(e) => {
                      e.stopPropagation();
                      setSegmentCurve(i, 0);
                    }}
                  >
                    <title>Drag up or down to bend, double-click to straighten</title>
                  </circle>
                );
              })}

              {displayPoints.map((p, i) => {
                const isSelected = selectedIndices.has(i);
                return (
                  <circle
                    key={`pt-${i}`}
                    cx={0}
                    cy={0}
                    r={POINT_RADIUS}
                    transform={`translate(${p.x * WIDTH} ${yToPixel(p.y)}) scale(${pointScaleX} ${pointScaleY})`}
                    className={`curve-lfo-editor__point${isSelected ? " curve-lfo-editor__point--selected" : ""}`}
                    onPointerDown={(e) => beginPointDrag(e, i)}
                    onDoubleClick={(e) => e.stopPropagation()}
                    onContextMenu={() => setMenuTarget({ type: "point", index: i })}
                  />
                );
              })}

              {marqueeRect && (
                <rect
                  x={marqueeRect.x}
                  y={marqueeRect.y}
                  width={marqueeRect.width}
                  height={marqueeRect.height}
                  className="curve-lfo-editor__marquee"
                  style={{ pointerEvents: "none" }}
                />
              )}
            </svg>
          </CtxTrigger>
          {showEnvelope && <span className="curve-lfo-editor__envelope-caption">{envelopeCaption(envelope, oneShot)}</span>}
          {readout && (
            <span
              className="curve-lfo-editor__readout"
              style={{
                left: `${(readout.x / WIDTH) * 100}%`,
                top: `${(clamp(readout.y - 22, 0, HEIGHT - 16) / HEIGHT) * 100}%`,
              }}
            >
              {readout.text}
            </span>
          )}

          {menuTarget?.type === "point" && (
            <PointMenu
              points={points}
              index={menuTarget.index}
              selectedIndices={selectedIndices}
              actions={{
                deleteIndices,
                copyIndices,
                setSegmentCurveForSet,
                bowSegmentsForSet,
                setPointX: (idx, v) =>
                  commitPoints(points.map((pt, i) => (i === idx ? { ...pt, x: clampNeighborX(points, idx, v) } : pt))),
                setPointY: (idx, v) => commitPoints(points.map((pt, i) => (i === idx ? { ...pt, y: v } : pt))),
                setSegmentCurve,
                scaleSelectionY,
              }}
            />
          )}

          {menuTarget?.type === "canvas" && (
            <CanvasMenu
              points={points}
              canPaste={curveClipboard !== null}
              presets={presets}
              actions={{
                paste: pasteClipboard,
                copyWholeCurve,
                selectAll,
                replaceCurve,
                resetToDefault: () => replaceCurve(DEFAULT_CURVE.map((p) => ({ ...p }))),
              }}
            />
          )}
        </CtxRoot>
      </div>
    </div>
  );
}
