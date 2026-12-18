/**
 * Every pointer and wheel gesture on Sequencer steps.
 * Node lane and panel differ only in their StepGeometry.
 *
 * Gate: drag paints, a seam click ties. Value rows: drag draws,
 * Shift is fine. Condition cycles on click. Alt+wheel nudges,
 * committing once the wheel rests. One undo step per gesture.
 */
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { useNumericValueEdit, type NumericValueEdit } from "@/lib/knob/Knob";
import { usePointerDrag } from "@/lib/drag/trackPointerDrag";
import { isTied } from "@/nodes/sequencerShared";
import { clamp } from "@/lib/math";
import {
  ROW_SPECS,
  cycleCondition,
  paintGates,
  setRowValues,
  stepIndexOf,
  toggleTie,
  valueAtFraction,
  viewRangeFor,
  type SequencerRow,
  type ValueRow,
  type ViewRange,
} from "@/nodes/sequencerEdit";
import type { MidiNoteDescriptor } from "@/types";

// Knob.tsx's PRECISE_DRAG_MULTIPLIER.
const PRECISE_MULTIPLIER = 6;
// Knob.tsx's WHEEL_COMMIT_DELAY_MS: wheels have no release.
const WHEEL_COMMIT_DELAY_MS = 350;
// A click that moves further is a drag.
const CLICK_SLOP_PX = 4;
// Seam target in screen px, at any canvas zoom.
const SEAM_SCREEN_PX = 12;

export type StepPreview = { row: "gate"; values: Map<number, boolean> } | { row: ValueRow; values: Map<number, number> };

export interface StepTarget {
  step: number;
  row: SequencerRow;
}

export interface StepGeometry {
  stepAt(clientX: number): number;
  rowAt(clientY: number): SequencerRow | null;
  // Height inside the row, 0 bottom to 1 top.
  fractionAt(row: ValueRow, clientY: number): number;
  // Layout px, for Shift fine drags.
  rowHeight(row: ValueRow): number;
  // Left step of the boundary under x, before validity checks.
  seamAt(clientX: number): number | null;
  // Screen px per layout px.
  zoom(): number;
}

/** Nearest boundary within the seam target, as its left step. */
export function seamNear(xLayout: number, cellW: number, zoom: number, numSteps: number): number | null {
  const half = Math.min(SEAM_SCREEN_PX / 2 / zoom, cellW / 3);
  const boundary = Math.round(xLayout / cellW);
  if (boundary < 1 || boundary > numSteps || Math.abs(xLayout - boundary * cellW) > half) return null;
  return boundary - 1;
}

export interface StepGestures {
  onPointerDown(e: React.PointerEvent): void;
  onPointerMove(e: React.PointerEvent): void;
  onPointerLeave(): void;
  onDoubleClick(e: React.MouseEvent): void;
  wheelRef: (el: HTMLElement | null) => void;
  preview: StepPreview | null;
  hover: StepTarget | null;
  hoverSeam: number | null;
  menuTarget: StepTarget | null;
  edit: NumericValueEdit;
  editTarget: StepTarget | null;
  isOn(step: number): boolean;
  storedValue(row: ValueRow, step: number): number | null;
  shownValue(row: ValueRow, step: number): number | null;
  tieOf(step: number): "none" | "bridge" | "open";
  canTie(step: number): boolean;
  setValues(row: ValueRow, values: Map<number, number>): void;
  resetRow(row: ValueRow): void;
  toggleTieAt(step: number): void;
  startEdit(target: StepTarget): void;
}

export function useStepGestures(args: {
  notes: MidiNoteDescriptor[];
  numSteps: number;
  stepLengthBeats: number;
  geometry: () => StepGeometry | null;
  commit: (notes: MidiNoteDescriptor[]) => void;
  views?: Partial<Record<ValueRow, ViewRange>>;
  // Any left press, before the gesture starts.
  onPress?: (target: StepTarget) => void;
}): StepGestures {
  const { notes, numSteps, stepLengthBeats, geometry, commit, views, onPress } = args;
  const [preview, setPreview] = useState<StepPreview | null>(null);
  const [hover, setHover] = useState<StepTarget | null>(null);
  const [hoverSeam, setHoverSeam] = useState<number | null>(null);
  const [menuTarget, setMenuTarget] = useState<StepTarget | null>(null);
  const [editTarget, setEditTarget] = useState<StepTarget | null>(null);
  const pointerDrag = usePointerDrag();

  const byStep = useMemo(() => {
    const map = new Map<number, MidiNoteDescriptor>();
    for (const n of notes) map.set(stepIndexOf(n, stepLengthBeats), n);
    return map;
  }, [notes, stepLengthBeats]);

  const viewOf = (row: ValueRow) => views?.[row] ?? viewRangeFor(row);
  const storedValue = (row: ValueRow, step: number) => {
    const note = byStep.get(step);
    return note ? ROW_SPECS[row].get(note, stepLengthBeats) : null;
  };
  const shownValue = (row: ValueRow, step: number) => {
    const base = storedValue(row, step);
    if (base === null || !preview || preview.row !== row) return base;
    return (preview.values as Map<number, number>).get(step) ?? base;
  };
  const isOn = (step: number) => {
    const p = preview?.row === "gate" ? preview.values.get(step) : undefined;
    return p ?? byStep.has(step);
  };
  const canTie = (left: number) =>
    left >= 0 && byStep.has(left) && ((left + 1 < numSteps && byStep.has(left + 1)) || isTied(byStep.get(left)));
  const tieOf = (step: number) =>
    !isTied(byStep.get(step)) ? "none" : step + 1 < numSteps && byStep.has(step + 1) ? "bridge" : "open";

  // Native listeners and timers read this.
  const latest = useRef({ notes, numSteps, stepLengthBeats, geometry, commit, byStep, viewOf });
  latest.current = { notes, numSteps, stepLengthBeats, geometry, commit, byStep, viewOf };

  const setValues = useCallback((row: ValueRow, values: Map<number, number>) => {
    const { notes, stepLengthBeats, commit } = latest.current;
    if (values.size > 0) commit(setRowValues(notes, row, values, stepLengthBeats));
  }, []);

  function resetRow(row: ValueRow) {
    const values = new Map<number, number>();
    for (const step of byStep.keys()) if (step < numSteps) values.set(step, ROW_SPECS[row].defaultValue);
    setValues(row, values);
  }

  function toggleTieAt(step: number) {
    commit(toggleTie(notes, step, stepLengthBeats));
  }

  function trackDrag(onMove: (ev: PointerEvent) => void, onUp: () => void) {
    pointerDrag.track({ onMove, onUp: () => onUp(), onCancel: () => setPreview(null) });
  }

  function beginGatePaint(first: number, g: StepGeometry) {
    const turnOn = !byStep.has(first);
    const values = new Map<number, boolean>([[first, turnOn]]);
    let last = first;
    setPreview({ row: "gate", values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = g.stepAt(ev.clientX);
        for (let s = Math.min(last, step); s <= Math.max(last, step); s++) values.set(s, turnOn);
        last = step;
        setHover({ step, row: "gate" });
        setPreview({ row: "gate", values: new Map(values) });
      },
      () => {
        setPreview(null);
        commit(paintGates(notes, values, stepLengthBeats));
      }
    );
  }

  function beginValueDraw(row: ValueRow, first: number, clientY: number, fine: boolean, g: StepGeometry) {
    const spec = ROW_SPECS[row];
    const view = viewOf(row);
    const values = new Map<number, number>();
    const put = (step: number, value: number) => {
      if (byStep.has(step)) values.set(step, clamp(value, spec.min, spec.max));
    };

    if (fine) {
      const start = storedValue(row, first);
      if (start === null) return;
      const span = view.max - view.min;
      put(first, start);
      setPreview({ row, values: new Map(values) });
      trackDrag(
        (ev) => {
          const dy = (clientY - ev.clientY) / g.zoom();
          put(first, Math.round(start + (dy / (g.rowHeight(row) * PRECISE_MULTIPLIER)) * span));
          setPreview({ row, values: new Map(values) });
        },
        () => {
          setPreview(null);
          setValues(row, values);
        }
      );
      return;
    }

    let lastStep = first;
    let lastValue = valueAtFraction(row, g.fractionAt(row, clientY), view);
    put(lastStep, lastValue);
    setPreview({ row, values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = g.stepAt(ev.clientX);
        const value = valueAtFraction(row, g.fractionAt(row, ev.clientY), view);
        // Interpolate skipped steps on fast drags.
        const span = Math.abs(step - lastStep);
        for (let k = 0; k <= span; k++) {
          const s = lastStep + Math.sign(step - lastStep) * k;
          put(s, span === 0 ? value : Math.round(lastValue + ((value - lastValue) * k) / span));
        }
        lastStep = step;
        lastValue = value;
        setHover({ step, row });
        setPreview({ row, values: new Map(values) });
      },
      () => {
        setPreview(null);
        setValues(row, values);
      }
    );
  }

  // Cycles on release, so a drag does nothing.
  function pressCondition(step: number, e: React.PointerEvent) {
    const note = byStep.get(step);
    if (!note) return;
    const dir = e.shiftKey ? -1 : 1;
    const x0 = e.clientX;
    const y0 = e.clientY;
    let moved = false;
    trackDrag(
      (ev) => {
        if (Math.hypot(ev.clientX - x0, ev.clientY - y0) > CLICK_SLOP_PX) moved = true;
      },
      () => {
        if (!moved) setValues("condition", new Map([[step, cycleCondition(note, dir)]]));
      }
    );
  }

  function onPointerDown(e: React.PointerEvent) {
    const g = geometry();
    if (!g) return;
    const row = g.rowAt(e.clientY);
    if (row === null) return;
    const step = g.stepAt(e.clientX);
    if (e.button === 2) {
      setMenuTarget({ step, row });
      return;
    }
    if (e.button !== 0) return;
    e.preventDefault();
    onPress?.({ step, row });
    if (row === "gate") {
      const seam = g.seamAt(e.clientX);
      if (seam !== null && canTie(seam)) {
        toggleTieAt(seam);
        return;
      }
      beginGatePaint(step, g);
      return;
    }
    // The second press of a double-click is Reset's.
    if (e.detail >= 2) return;
    if (ROW_SPECS[row].display === "label") pressCondition(step, e);
    else beginValueDraw(row, step, e.clientY, e.shiftKey, g);
  }

  function onPointerMove(e: React.PointerEvent) {
    if (pointerDrag.active()) return;
    const g = geometry();
    if (!g) return;
    const row = g.rowAt(e.clientY);
    const step = g.stepAt(e.clientX);
    setHover(row === null ? null : { step, row });
    const seam = row === "gate" ? g.seamAt(e.clientX) : null;
    setHoverSeam(seam !== null && canTie(seam) ? seam : null);
  }

  function onPointerLeave() {
    setHover(null);
    setHoverSeam(null);
  }

  function onDoubleClick(e: React.MouseEvent) {
    const g = geometry();
    if (!g) return;
    const row = g.rowAt(e.clientY);
    if (row === null || row === "gate") return;
    const step = g.stepAt(e.clientX);
    if (byStep.has(step)) setValues(row, new Map([[step, ROW_SPECS[row].defaultValue]]));
  }

  // Native and non-passive, to block canvas zoom and scroll.
  const [wheelEl, setWheelEl] = useState<HTMLElement | null>(null);
  const wheelValues = useRef<{ row: ValueRow; values: Map<number, number> } | null>(null);
  const wheelTimer = useRef(0);
  useEffect(() => {
    const el = wheelEl;
    if (!el) return;
    function flush() {
      const pending = wheelValues.current;
      wheelValues.current = null;
      setPreview(null);
      if (pending) setValues(pending.row, pending.values);
    }
    function onWheel(e: WheelEvent) {
      if (!e.altKey) return;
      const { geometry, byStep, stepLengthBeats, viewOf } = latest.current;
      const g = geometry();
      const row = g?.rowAt(e.clientY);
      if (!g || !row || row === "gate") return;
      e.preventDefault();
      e.stopPropagation();
      const step = g.stepAt(e.clientX);
      const note = byStep.get(step);
      if (!note) return;
      // Chromium may turn Shift+wheel into deltaX.
      const delta = e.deltaY !== 0 ? e.deltaY : e.deltaX;
      if (delta === 0) return;
      const spec = ROW_SPECS[row];
      const view = viewOf(row);
      const unit = e.shiftKey ? 1 : Math.max(1, Math.round((view.max - view.min) * 0.02));
      if (wheelValues.current && wheelValues.current.row !== row) flush();
      const pending = wheelValues.current ?? { row, values: new Map<number, number>() };
      const current = pending.values.get(step) ?? spec.get(note, stepLengthBeats);
      pending.values.set(step, clamp(current - Math.sign(delta) * unit, spec.min, spec.max));
      wheelValues.current = pending;
      setPreview({ row, values: new Map(pending.values) });
      window.clearTimeout(wheelTimer.current);
      wheelTimer.current = window.setTimeout(flush, WHEEL_COMMIT_DELAY_MS);
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => {
      el.removeEventListener("wheel", onWheel);
      window.clearTimeout(wheelTimer.current);
      // Unmounted mid-gesture: still commit.
      const pending = wheelValues.current;
      wheelValues.current = null;
      if (pending) setValues(pending.row, pending.values);
    };
  }, [wheelEl, setValues]);

  // Set value field, placed by the layout.
  const editRow: ValueRow = editTarget && editTarget.row !== "gate" ? editTarget.row : "velocity";
  const editSpec = ROW_SPECS[editRow];
  const edit = useNumericValueEdit(
    editSpec.min,
    editSpec.max,
    (v) => {
      if (editTarget) setPreview({ row: editRow, values: new Map([[editTarget.step, Math.round(v)]]) });
    },
    (v) => {
      setPreview(null);
      if (editTarget) setValues(editRow, new Map([[editTarget.step, Math.round(v)]]));
    }
  );
  useEffect(() => {
    if (!edit.editing) setEditTarget(null);
  }, [edit.editing]);

  function startEdit(target: StepTarget) {
    if (target.row === "gate") return;
    const v = storedValue(target.row, target.step);
    if (v === null) return;
    setEditTarget(target);
    edit.startEdit(v);
  }

  return {
    onPointerDown,
    onPointerMove,
    onPointerLeave,
    onDoubleClick,
    wheelRef: setWheelEl,
    preview,
    hover,
    hoverSeam,
    menuTarget,
    edit,
    editTarget,
    isOn,
    storedValue,
    shownValue,
    tieOf,
    canTie,
    setValues,
    resetRow,
    toggleTieAt,
    startEdit,
  };
}
