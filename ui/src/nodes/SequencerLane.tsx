/**
 * The Sequencer node's step lane: one gate strip over one value lane, with
 * lens tabs picking which per-step value the lane draws: bars for
 * Velocity, Decay, Pitch and Chance, stacked hit segments for Ratchet, a
 * short label for Condition. It replaced a stack
 * of 16px knobs per step (one row per value), where a pattern's shape read
 * as dial angles and a ramp over 16 steps took 16 drags. A later per-step
 * value is one more lens, not one more row.
 *
 * Gestures follow Loom's Knob (lib/knob/Knob.tsx), so nothing is new:
 * - Gate strip: click a step on or off, drag across to paint. Click the
 *   seam between two lit steps to tie the first into the second (legato,
 *   SequencerProcessor's beyond-MIDI DESIGN NOTE); click it again to untie.
 *   A tie whose next step is off still holds to that step's start, so it
 *   stays drawn as an open stub and its seam still unties it.
 * - Value lane: drag draws the lens across active steps, straight-line
 *   filled on a fast drag. Shift-drag adjusts the step under the pointer
 *   finely, six times the travel, like a knob. Double-click resets a step.
 *   Right-click: Set Value, Reset Step, Reset Row. Alt+wheel nudges the
 *   hovered step, Shift for one unit, committing once the wheel is still.
 * - Plain wheel scrolls a pattern longer than one bar sideways.
 * - Condition lens: a click cycles a step forward, Shift+click back, the
 *   right-click menu picks one directly.
 *
 * Groove hints: a swung odd step's gate is drawn late by the swing amount,
 * and with a Scale on the Pitch lens draws the snapped pitch over a ghost
 * of the raw value. With a non-Forward Direction the step highlight follows
 * the step the processor reports, not the time position.
 *
 * Every gesture previews locally and commits once (one setSequencerSteps
 * call, one undo step), the knobs' own contract. The lens is per-session
 * view state (sequencerView.ts), never saved.
 */
import {
  memo,
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
  type PointerEvent as ReactPointerEvent,
  type ReactNode,
  type WheelEvent as ReactWheelEvent,
} from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { PianoRollPlayhead } from "@/nodes/pianoRollShared";
import { KnobValueText, useNumericValueEdit } from "@/lib/knob/Knob";
import { CONDITION_LABELS, CONDITION_SHORT, clamp, findStep, isTied, snapOffset } from "@/nodes/sequencerShared";
import { ROW_LABELS, ROW_SPECS, VALUE_ROWS, paintGates, setRowValues, toggleTie, type ValueRow } from "@/nodes/sequencerEdit";
import { DEFAULT_LENS, useSequencerView } from "@/nodes/sequencerView";
import type { MidiNoteDescriptor } from "@/types";

// The narrowest a step column gets (1/16 in 4/4). Slower rates widen the
// columns so one bar still fills the fixed-width window.
export const COLUMN_W = 30;
const GATE_H = 18;
const LANE_H = 56;
const STEP_AREA_H = GATE_H + LANE_H;
// How far a fully swung step's gate is drawn late. Half a step would push
// the pill into the next column, so it is a hint, not to scale.
const GATE_SWING_PX = 7;
// The seam between two gate pills: this close to a column edge, a click
// ties or unties instead of painting. Matches the pill's own inset.
const SEAM_PX = 5;
// Knob.tsx's PRECISE_DRAG_MULTIPLIER: Shift stretches the same value change
// over six times the pointer travel.
const PRECISE_MULTIPLIER = 6;
// Knob.tsx's WHEEL_COMMIT_DELAY_MS: the wheel has no release event.
const WHEEL_COMMIT_DELAY_MS = 350;

// Plain wheel over the steps scrolls them sideways. Alt+wheel belongs to
// the lane's own nudge (below), so it is left alone here.
function scrollStepsWithWheel(e: ReactWheelEvent<HTMLDivElement>) {
  if (e.altKey) return;
  const el = e.currentTarget;
  if (el.scrollWidth <= el.clientWidth) return;
  el.scrollLeft += e.deltaX !== 0 ? e.deltaX : e.deltaY;
}

// The one-bar window over the steps, with a drawn scrollbar under it when
// the pattern is longer. Not a native scroller on purpose: Chromium composites
// every user-scrollable box at this DPI, and on a large graph each composited
// scroller splits the page into dozens of overlap layers that every later
// re-layerize pays for (node drag p95 53 -> 36 ms on a project with fourteen
// Sequencers). The window clips with overflow: hidden, the wheel scrolls it
// from script (scrollStepsWithWheel), and the bar mirrors the old native one:
// same 10px strip, a pill thumb to drag, a click on the track jumps there.
function StepWindow({ width, scrolls, children }: { width: number; scrolls: boolean; children: ReactNode }) {
  const areaRef = useRef<HTMLDivElement>(null);
  const trackRef = useRef<HTMLDivElement>(null);
  const thumbRef = useRef<HTMLDivElement>(null);

  // Thumb size and position from the window's scroll state.
  const syncThumb = useCallback(() => {
    const area = areaRef.current;
    const thumb = thumbRef.current;
    if (!area || !thumb) return;
    const range = area.scrollWidth - area.clientWidth;
    const thumbW = Math.max(16, (area.clientWidth / area.scrollWidth) * area.clientWidth);
    thumb.style.width = `${thumbW}px`;
    thumb.style.transform = `translateX(${range > 0 ? (area.scrollLeft / range) * (area.clientWidth - thumbW) : 0}px)`;
  }, []);

  useLayoutEffect(() => {
    const area = areaRef.current;
    if (!scrolls || !area) return;
    syncThumb();
    area.addEventListener("scroll", syncThumb, { passive: true });
    const ro = new ResizeObserver(syncThumb);
    ro.observe(area);
    if (area.firstElementChild) ro.observe(area.firstElementChild);
    return () => {
      area.removeEventListener("scroll", syncThumb);
      ro.disconnect();
    };
  }, [scrolls, syncThumb]);

  // Track px to scrollLeft px. The canvas zoom scales pointer deltas, so they
  // are divided by it (bounding width over layout width).
  function scrollPerTrackPx(): { area: HTMLDivElement; perPx: number; zoom: number } | null {
    const area = areaRef.current;
    const thumb = thumbRef.current;
    if (!area || !thumb) return null;
    const free = area.clientWidth - thumb.offsetWidth;
    const zoom = area.offsetWidth > 0 ? area.getBoundingClientRect().width / area.offsetWidth : 1;
    return { area, perPx: free > 0 ? (area.scrollWidth - area.clientWidth) / free : 0, zoom: zoom > 0 ? zoom : 1 };
  }

  function dragThumb(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.stopPropagation();
    const g = scrollPerTrackPx();
    if (!g) return;
    const startX = e.clientX;
    const startScroll = g.area.scrollLeft;
    const target = e.currentTarget;
    target.setPointerCapture(e.pointerId);
    const move = (ev: globalThis.PointerEvent) => {
      g.area.scrollLeft = startScroll + ((ev.clientX - startX) / g.zoom) * g.perPx;
    };
    const up = () => {
      target.removeEventListener("pointermove", move);
      target.removeEventListener("pointerup", up);
      target.removeEventListener("pointercancel", up);
    };
    target.addEventListener("pointermove", move);
    target.addEventListener("pointerup", up);
    target.addEventListener("pointercancel", up);
  }

  function jumpTrack(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0 || e.target !== trackRef.current) return;
    const g = scrollPerTrackPx();
    const track = trackRef.current;
    if (!g || !track || !thumbRef.current) return;
    const x = (e.clientX - track.getBoundingClientRect().left) / g.zoom;
    g.area.scrollLeft = (x - thumbRef.current.offsetWidth / 2) * g.perPx;
  }

  return (
    <>
      <div
        ref={areaRef}
        className={`nodrag nopan nowheel sequencer-node__step-area${scrolls ? " sequencer-node__step-area--scrolls" : ""}`}
        style={{ width }}
        onWheel={scrollStepsWithWheel}
      >
        {children}
      </div>
      {scrolls && (
        <div ref={trackRef} className="nodrag nopan sequencer-node__step-bar" style={{ width }} onPointerDown={jumpTrack}>
          <div ref={thumbRef} className="sequencer-node__step-thumb" onPointerDown={dragThumb} />
        </div>
      )}
    </>
  );
}

type Preview = { row: "gate"; values: Map<number, boolean> } | { row: ValueRow; values: Map<number, number> };

interface ViewRange {
  min: number;
  max: number;
}

// The span the lane draws. Pitch's stored range is +-36 semitones, which
// leaves under a pixel per semitone in the lane, so it shows +-12 and widens
// to +-24 or +-36 only when a step already goes past.
function viewRangeFor(lens: ValueRow, values: number[]): ViewRange {
  const spec = ROW_SPECS[lens];
  if (lens !== "pitch") return { min: spec.min, max: spec.max };
  const peak = values.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
  const r = Math.min(spec.max, peak > 24 ? 36 : peak > 12 ? 24 : 12);
  return { min: -r, max: r };
}

function fractionOf(value: number, view: ViewRange): number {
  return view.max > view.min ? clamp((value - view.min) / (view.max - view.min), 0, 1) : 0;
}

interface StepColumnProps {
  on: boolean;
  value: number | null; // null: an inactive step, nothing to draw
  ghost: number | null; // Pitch with a Scale on: the raw value behind the snapped one
  lens: ValueRow;
  zero: number; // the bar's base, as a fraction of the lane height
  viewMin: number;
  viewMax: number;
  width: number;
  beatBoundary: boolean;
  hovered: boolean;
  gateShift: number; // px, a swung step's late start
  // Held legato into the next step: a bridge into a lit one, an open stub
  // when the next step is off or past the end.
  tie: "none" | "bridge" | "open";
}

function StepColumnImpl({ on, value, ghost, lens, zero, viewMin, viewMax, width, beatBoundary, hovered, gateShift, tie }: StepColumnProps) {
  const spec = ROW_SPECS[lens];
  const barFor = (v: number, extra = "") => {
    const pos = fractionOf(v, { min: viewMin, max: viewMax });
    const bottom = Math.min(zero, pos);
    const height = Math.max(Math.abs(pos - zero), 0.03);
    return (
      <div
        className={`sequencer-lane__bar sequencer-lane__bar--${lens}${extra}`}
        style={{ bottom: `${bottom * 100}%`, height: `${height * 100}%` }}
      />
    );
  };
  let body: ReactNode = <div className="sequencer-lane__rest" />;
  if (value !== null) {
    if (spec.display === "segments") {
      body = (
        <div className="sequencer-lane__segments">
          {Array.from({ length: value }, (_, i) => (
            <div key={i} className={`sequencer-lane__segment sequencer-lane__segment--${lens}`} />
          ))}
        </div>
      );
    } else if (spec.display === "label") {
      const text = CONDITION_SHORT[value] ?? "";
      body = text ? (
        <span className={`sequencer-lane__label sequencer-lane__label--${lens}`}>{text}</span>
      ) : (
        <div className="sequencer-lane__always" />
      );
    } else {
      body = (
        <>
          {ghost !== null && barFor(ghost, " sequencer-lane__bar--ghost")}
          {barFor(value)}
        </>
      );
    }
  }
  return (
    <div
      className={`sequencer-node__step-column${beatBoundary ? " sequencer-node__step-column--beat-boundary" : ""}${
        hovered ? " sequencer-node__step-column--hover" : ""
      }`}
      style={{ width }}
    >
      <div className="sequencer-lane__gate-cell" style={{ height: GATE_H }}>
        <div
          className={`sequencer-lane__gate${on ? " sequencer-lane__gate--on" : ""}`}
          style={gateShift ? { transform: `translateX(${gateShift}px)` } : undefined}
        />
        {tie !== "none" && on && (
          <div className={`sequencer-lane__tie${tie === "open" ? " sequencer-lane__tie--open" : ""}`} />
        )}
      </div>
      <div className="sequencer-lane__value-cell" style={{ height: LANE_H }}>
        {body}
      </div>
    </div>
  );
}
const StepColumn = memo(StepColumnImpl);

export interface SequencerLaneProps {
  nodeId: number;
  notes: MidiNoteDescriptor[];
  numSteps: number;
  // The window's fixed width and each step's column width, both px.
  windowW: number;
  columnW: number;
  stepLengthBeats: number;
  stepsPerBeat: number;
  patternLengthBeats: number;
  anchorPpq: number;
  oneShot: boolean;
  // Groove pass: Swing 0..1, the Scale's intervals (null when Off), and
  // whether Direction is Forward (the playhead then follows time).
  swing: number;
  scaleIntervals: number[] | null;
  forward: boolean;
  onCommit: (notes: MidiNoteDescriptor[]) => void;
}

function SequencerLaneImpl({
  nodeId,
  notes,
  numSteps,
  windowW,
  columnW,
  stepLengthBeats,
  stepsPerBeat,
  patternLengthBeats,
  anchorPpq,
  oneShot,
  swing,
  scaleIntervals,
  forward,
  onCommit,
}: SequencerLaneProps) {
  const lens = useSequencerView((s) => s.lens[nodeId] ?? DEFAULT_LENS);
  const setLens = useSequencerView((s) => s.setLens);
  const spec = ROW_SPECS[lens];

  const [preview, setPreview] = useState<Preview | null>(null);
  const [hover, setHover] = useState<number | null>(null);
  const [menuStep, setMenuStep] = useState<number | null>(null);
  const [editStep, setEditStep] = useState<number | null>(null);
  const gridRef = useRef<HTMLDivElement>(null);

  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  // Stored value per step for the current lens, null where the step is off.
  const stored: (number | null)[] = Array.from({ length: numSteps }, (_, step) => {
    const note = findStep(notes, step, stepLengthBeats);
    return note ? spec.get(note, stepLengthBeats) : null;
  });
  const valueAt = (step: number): number | null => {
    const base = stored[step];
    if (base === null) return null;
    if (preview && preview.row === lens) {
      const v = (preview.values as Map<number, number>).get(step);
      if (v !== undefined) return v;
    }
    return base;
  };
  const shown = stored.map((_, step) => valueAt(step));
  const view = viewRangeFor(
    lens,
    shown.filter((v): v is number => v !== null)
  );
  const zero = spec.bipolar ? fractionOf(0, view) : 0;
  const snapping = lens === "pitch" && scaleIntervals !== null;

  // Latest render's data for the native wheel listener, attached once.
  const latest = useRef({ notes, lens, stored, view, numSteps, columnW, stepLengthBeats, onCommit });
  latest.current = { notes, lens, stored, view, numSteps, columnW, stepLengthBeats, onCommit };

  const commitValues = useCallback((row: ValueRow, values: Map<number, number>) => {
    const { notes, stepLengthBeats, onCommit } = latest.current;
    if (values.size > 0) onCommit(setRowValues(notes, row, values, stepLengthBeats));
  }, []);

  // Pointer geometry. The canvas zoom scales the grid, so positions are
  // measured against its bounding box and divided back to layout px.
  function geometry() {
    const grid = gridRef.current;
    if (!grid) return null;
    const rect = grid.getBoundingClientRect();
    const zoom = rect.height > 0 ? rect.height / STEP_AREA_H : 1;
    return {
      rect,
      zoom,
      stepAt: (clientX: number) => clamp(Math.floor((clientX - rect.left) / (columnW * zoom)), 0, numSteps - 1),
      yAt: (clientY: number) => (clientY - rect.top) / zoom,
      valueAt: (clientY: number) => {
        const y = (clientY - rect.top) / zoom - GATE_H;
        const f = clamp(1 - y / LANE_H, 0, 1);
        // Segments: the pointer's height picks how many are lit.
        if (spec.display === "segments") return clamp(Math.ceil(f * view.max), view.min, view.max);
        return Math.round(view.min + f * (view.max - view.min));
      },
    };
  }

  // Shared window-listener drag idiom (SequencerEditor.tsx's trackDrag). A
  // cancelled pointer drops the gesture with no commit.
  function trackDrag(onMove: (ev: PointerEvent) => void, onUp: () => void) {
    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", handleUp);
      window.removeEventListener("pointercancel", handleCancel);
      dragCleanupRef.current = null;
    }
    function handleUp() {
      cleanup();
      onUp();
    }
    function handleCancel() {
      cleanup();
      setPreview(null);
    }
    dragCleanupRef.current?.();
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", handleUp);
    window.addEventListener("pointercancel", handleCancel);
    dragCleanupRef.current = cleanup;
  }

  function beginGatePaint(first: number, g: NonNullable<ReturnType<typeof geometry>>) {
    const turnOn = stored[first] === null;
    const values = new Map<number, boolean>([[first, turnOn]]);
    let last = first;
    setPreview({ row: "gate", values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = g.stepAt(ev.clientX);
        for (let s = Math.min(last, step); s <= Math.max(last, step); s++) values.set(s, turnOn);
        last = step;
        setHover(step);
        setPreview({ row: "gate", values: new Map(values) });
      },
      () => {
        setPreview(null);
        onCommit(paintGates(notes, values, stepLengthBeats));
      }
    );
  }

  function beginValueDraw(first: number, clientY: number, fine: boolean, g: NonNullable<ReturnType<typeof geometry>>) {
    const row = lens;
    const values = new Map<number, number>();
    const put = (step: number, value: number) => {
      if (stored[step] !== null) values.set(step, clamp(value, spec.min, spec.max));
    };

    if (fine) {
      // Shift: the one step under the pointer, relative to where it was.
      const start = stored[first];
      if (start === null) return;
      const startY = clientY;
      const span = view.max - view.min;
      put(first, start);
      setPreview({ row, values: new Map(values) });
      trackDrag(
        (ev) => {
          const dy = (startY - ev.clientY) / g.zoom;
          put(first, Math.round(start + (dy / (LANE_H * PRECISE_MULTIPLIER)) * span));
          setPreview({ row, values: new Map(values) });
        },
        () => {
          setPreview(null);
          commitValues(row, values);
        }
      );
      return;
    }

    let lastStep = first;
    let lastValue = g.valueAt(clientY);
    put(lastStep, lastValue);
    setPreview({ row, values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = g.stepAt(ev.clientX);
        const value = g.valueAt(ev.clientY);
        // Fill skipped steps on a fast drag with a straight line.
        const span = Math.abs(step - lastStep);
        for (let k = 0; k <= span; k++) {
          const s = lastStep + Math.sign(step - lastStep) * k;
          put(s, span === 0 ? value : Math.round(lastValue + ((value - lastValue) * k) / span));
        }
        lastStep = step;
        lastValue = value;
        setHover(step);
        setPreview({ row, values: new Map(values) });
      },
      () => {
        setPreview(null);
        commitValues(row, values);
      }
    );
  }

  function handlePointerDown(e: ReactPointerEvent<HTMLDivElement>) {
    const g = geometry();
    if (!g) return;
    const step = g.stepAt(e.clientX);
    // Right-click: remember the step for the context menu, nothing else.
    if (e.button === 2) {
      setMenuStep(step);
      return;
    }
    if (e.button !== 0) return;
    e.preventDefault();
    if (g.yAt(e.clientY) < GATE_H) {
      // A seam between two lit steps ties them; a tied step's seam always
      // unties, even once the next step is off. Anywhere else paints.
      const x = (e.clientX - g.rect.left) / g.zoom - step * columnW;
      const left = x >= columnW - SEAM_PX ? step : x <= SEAM_PX ? step - 1 : -1;
      const canTie = left + 1 < numSteps && stored[left + 1] !== null;
      if (left >= 0 && stored[left] !== null && (canTie || isTied(findStep(notes, left, stepLengthBeats)))) {
        onCommit(toggleTie(notes, left, stepLengthBeats));
        return;
      }
      beginGatePaint(step, g);
    } else if (spec.display === "label") {
      // Condition: a click steps through the choices, no drawing.
      const current = stored[step];
      if (current === null || e.detail >= 2) return;
      const count = spec.max - spec.min + 1;
      const next = spec.min + ((current - spec.min + (e.shiftKey ? -1 : 1) + count) % count);
      commitValues(lens, new Map([[step, next]]));
    } else if (e.detail < 2) {
      // A second click is a double-click: Reset handles it, not a redraw.
      beginValueDraw(step, e.clientY, e.shiftKey, g);
    }
  }

  function handleDoubleClick(e: React.MouseEvent<HTMLDivElement>) {
    const g = geometry();
    if (!g || g.yAt(e.clientY) < GATE_H) return;
    const step = g.stepAt(e.clientX);
    if (stored[step] === null) return;
    commitValues(lens, new Map([[step, spec.defaultValue]]));
  }

  function handlePointerMove(e: ReactPointerEvent<HTMLDivElement>) {
    if (dragCleanupRef.current) return; // a drag tracks hover itself
    const g = geometry();
    if (g) setHover(g.stepAt(e.clientX));
  }

  // Alt+wheel nudges the hovered step. Native and non-passive, like the
  // knob's, so it can stop the canvas zoom and the sideways scroll.
  const wheelValues = useRef<{ row: ValueRow; values: Map<number, number> } | null>(null);
  const wheelTimer = useRef(0);
  useEffect(() => {
    const el = gridRef.current;
    if (!el) return;
    function flush() {
      const pending = wheelValues.current;
      wheelValues.current = null;
      setPreview(null);
      if (pending) commitValues(pending.row, pending.values);
    }
    function onWheel(e: WheelEvent) {
      if (!e.altKey) return;
      e.preventDefault();
      e.stopPropagation();
      const { lens, stored, view, numSteps, columnW } = latest.current;
      const rect = el!.getBoundingClientRect();
      const zoom = rect.height > 0 ? rect.height / STEP_AREA_H : 1;
      const step = clamp(Math.floor((e.clientX - rect.left) / (columnW * zoom)), 0, numSteps - 1);
      const base = stored[step];
      if (base === null) return;
      // Chromium may turn Shift+wheel into deltaX.
      const delta = e.deltaY !== 0 ? e.deltaY : e.deltaX;
      if (delta === 0) return;
      const rowSpec = ROW_SPECS[lens];
      const unit = e.shiftKey ? 1 : Math.max(1, Math.round((view.max - view.min) * 0.02));
      if (wheelValues.current && wheelValues.current.row !== lens) flush();
      const pending = wheelValues.current ?? { row: lens, values: new Map<number, number>() };
      const current = pending.values.get(step) ?? base;
      const next = clamp(current - Math.sign(delta) * unit, rowSpec.min, rowSpec.max);
      pending.values.set(step, next);
      wheelValues.current = pending;
      setPreview({ row: lens, values: new Map(pending.values) });
      window.clearTimeout(wheelTimer.current);
      wheelTimer.current = window.setTimeout(flush, WHEEL_COMMIT_DELAY_MS);
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => {
      el.removeEventListener("wheel", onWheel);
      window.clearTimeout(wheelTimer.current);
      // Unmounted mid-gesture: still commit, or the change is never saved.
      const pending = wheelValues.current;
      wheelValues.current = null;
      if (pending) commitValues(pending.row, pending.values);
    };
  }, [commitValues]);

  // Set Value from the context menu: a small field over the step's bar.
  const edit = useNumericValueEdit(
    spec.min,
    spec.max,
    (v) => {
      if (editStep !== null) setPreview({ row: lens, values: new Map([[editStep, Math.round(v)]]) });
    },
    (v) => {
      setPreview(null);
      if (editStep !== null) commitValues(lens, new Map([[editStep, Math.round(v)]]));
    }
  );
  useEffect(() => {
    if (!edit.editing) setEditStep(null);
  }, [edit.editing]);

  function resetRow() {
    const values = new Map<number, number>();
    stored.forEach((v, step) => {
      if (v !== null) values.set(step, spec.defaultValue);
    });
    commitValues(lens, values);
  }

  const menuActive = menuStep !== null && stored[menuStep] !== null;
  const readStep = hover;
  let readout = "";
  if (readStep !== null && readStep < numSteps) {
    const gatePreview = preview?.row === "gate" ? preview.values.get(readStep) : undefined;
    const lit = gatePreview ?? stored[readStep] !== null;
    const v = valueAt(readStep);
    let text = lit && v !== null ? spec.format(v) : lit ? "on" : "off";
    if (lit && v !== null && snapping) {
      const snapped = snapOffset(v, scaleIntervals);
      if (snapped !== v) text = `${spec.format(v)} > ${spec.format(snapped)}`;
    }
    readout = `Step ${readStep + 1}  ${text}`;
  }

  return (
    <div className="sequencer-lane">
      <div className="sequencer-lane__tabs" role="tablist" aria-label="Step lane lens">
        {VALUE_ROWS.map((row) => (
          <button
            key={row}
            type="button"
            role="tab"
            aria-selected={lens === row}
            onClick={() => setLens(nodeId, row)}
            className={`nodrag sequencer-lane__tab sequencer-lane__tab--${row}${lens === row ? " sequencer-lane__tab--on" : ""}`}
            title={`Draw ${ROW_LABELS[row]} in the lane`}
          >
            {ROW_LABELS[row]}
          </button>
        ))}
        <span className="sequencer-lane__readout">{readout}</span>
      </div>

      <StepWindow width={windowW} scrolls={numSteps * columnW > windowW + 0.5}>
        <RadixContextMenu.Root>
          <RadixContextMenu.Trigger asChild>
            <div
              ref={gridRef}
              className="sequencer-lane__grid"
              style={{ width: numSteps * columnW, height: STEP_AREA_H }}
              onPointerDown={handlePointerDown}
              onPointerMove={handlePointerMove}
              onPointerLeave={() => setHover(null)}
              onDoubleClick={handleDoubleClick}
            >
              {spec.bipolar && <div className="sequencer-lane__zero" style={{ top: GATE_H + (1 - zero) * LANE_H }} />}
              {Array.from({ length: numSteps }, (_, step) => {
                const gatePreview = preview?.row === "gate" ? preview.values.get(step) : undefined;
                const raw = gatePreview === false ? null : shown[step];
                const snapped = raw !== null && snapping ? snapOffset(raw, scaleIntervals) : raw;
                return (
                  <StepColumn
                    key={step}
                    on={gatePreview ?? stored[step] !== null}
                    value={snapped}
                    ghost={snapping && raw !== null && snapped !== raw ? raw : null}
                    gateShift={step % 2 === 1 ? Math.round(swing * GATE_SWING_PX) : 0}
                    tie={
                      !isTied(findStep(notes, step, stepLengthBeats))
                        ? "none"
                        : step + 1 < numSteps && stored[step + 1] !== null
                          ? "bridge"
                          : "open"
                    }
                    lens={lens}
                    zero={zero}
                    viewMin={view.min}
                    viewMax={view.max}
                    width={columnW}
                    beatBoundary={step % stepsPerBeat === 0}
                    hovered={hover === step}
                  />
                );
              })}
              <PianoRollPlayhead
                numSteps={numSteps}
                patternLengthBeats={patternLengthBeats}
                rowCount={1}
                cellPx={columnW}
                rowPx={STEP_AREA_H}
                labelWidthPx={0}
                stepLengthBeats={stepLengthBeats}
                anchorPpq={anchorPpq}
                oneShot={oneShot}
                stepNodeId={forward ? undefined : nodeId}
              />
              {edit.editing && editStep !== null && (
                <div
                  className="sequencer-lane__edit"
                  style={{ left: editStep * columnW, top: GATE_H + 2 }}
                  onPointerDown={(e) => e.stopPropagation()}
                >
                  <KnobValueText edit={edit}>{null}</KnobValueText>
                </div>
              )}
            </div>
          </RadixContextMenu.Trigger>
          <RadixContextMenu.Portal>
            <RadixContextMenu.Content className="knob__menu popup-surface popup-menu" onCloseAutoFocus={(e) => e.preventDefault()}>
              <RadixContextMenu.Item
                disabled={!menuActive}
                onSelect={() => {
                  if (menuStep === null || stored[menuStep] === null) return;
                  setEditStep(menuStep);
                  edit.startEdit(stored[menuStep]!);
                }}
                className="knob__menu-item popup-surface__item"
              >
                Set {spec.label}…
              </RadixContextMenu.Item>
              <RadixContextMenu.Item
                disabled={!menuActive}
                onSelect={() => {
                  if (menuStep !== null) commitValues(lens, new Map([[menuStep, spec.defaultValue]]));
                }}
                className="knob__menu-item popup-surface__item"
              >
                Reset Step
              </RadixContextMenu.Item>
              <RadixContextMenu.Item onSelect={resetRow} className="knob__menu-item popup-surface__item">
                Reset {spec.label} Row
              </RadixContextMenu.Item>
              {spec.display === "label" && menuActive && (
                <>
                  <RadixContextMenu.Separator className="context-menu__separator" />
                  {CONDITION_LABELS.map((label, value) => (
                    <RadixContextMenu.Item
                      key={label}
                      onSelect={() => {
                        if (menuStep !== null) commitValues(lens, new Map([[menuStep, value]]));
                      }}
                      className="knob__menu-item popup-surface__item"
                    >
                      {stored[menuStep!] === value ? `${label} \u2713` : label}
                    </RadixContextMenu.Item>
                  ))}
                </>
              )}
            </RadixContextMenu.Content>
          </RadixContextMenu.Portal>
        </RadixContextMenu.Root>
      </StepWindow>
    </div>
  );
}

export const SequencerLane = memo(SequencerLaneImpl);
