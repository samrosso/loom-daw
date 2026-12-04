/**
 * DragNumberInput: a number field that also drags like a knob. Replaces the
 * plain <input type="number"> fields across the app.
 *
 * Vertical drag changes the value one `step` per few pixels, up = increase,
 * Shift = finer, endless via VerticalWrapDrag (same feel as LengthField and
 * Knob). A click without movement focuses the field with its text selected,
 * for typing. Enter or blur commits the typed text, Escape discards it.
 *
 * The caller picks its commit model: `onChange` fires on every drag step and
 * on a typed commit (live, for state that is cheap to set), `onCommit` fires
 * once when a drag ends or a typed value commits (for undoable edits).
 * Either alone is fine.
 */
import { useEffect, useRef, useState } from "react";
import { VerticalWrapDrag } from "@/lib/drag/wrapDrag";

// Pixel travel before a press counts as a drag instead of a click.
const DRAG_THRESHOLD_PX = 3;
// Pixel travel per step. Shift without a fineStep uses 4x the travel.
const DRAG_PX_PER_STEP = 4;
const PRECISE_DRAG_MULTIPLIER = 4;
const HELD_RELEASE_MS = 500;

function decimalsOf(n: number): number {
  const s = String(n);
  const dot = s.indexOf(".");
  return dot < 0 ? 0 : s.length - dot - 1;
}

export interface DragNumberInputProps {
  // null shows the placeholder: no value, or a mixed selection.
  value: number | null;
  onChange?: (value: number) => void;
  // null only with allowEmpty, when the typed text was cleared.
  onCommit?: (value: number | null) => void;
  min?: number;
  max?: number;
  // Drag and arrow-key unit.
  step?: number;
  // Shift-drag unit. Omitted: same step, 4x the travel.
  fineStep?: number;
  // Rounding of dragged and typed values. Default: the finer step's decimals.
  decimals?: number;
  // Where a drag starts while value is null.
  dragFrom?: number;
  allowEmpty?: boolean;
  format?: (value: number) => string;
  disabled?: boolean;
  readOnly?: boolean;
  id?: string;
  className?: string;
  title?: string;
  placeholder?: string;
  "aria-label"?: string;
}

export function DragNumberInput({
  value,
  onChange,
  onCommit,
  min = -Infinity,
  max = Infinity,
  step = 1,
  fineStep,
  decimals,
  dragFrom,
  allowEmpty,
  format,
  disabled,
  readOnly,
  id,
  className,
  title,
  placeholder,
  "aria-label": ariaLabel,
}: DragNumberInputProps) {
  const places = decimals ?? decimalsOf(fineStep ?? step);
  const normalize = (v: number) => Number(Math.min(max, Math.max(min, v)).toFixed(places));
  const show = (v: number | null) => (v === null ? "" : format ? format(v) : String(normalize(v)));

  const inputRef = useRef<HTMLInputElement>(null);
  // Typed text while focused, null otherwise.
  const [text, setText] = useState<string | null>(null);
  const focusText = useRef("");
  const discard = useRef(false);

  // The dragged value, held after release until the caller's value catches
  // up, so an onCommit-only caller doesn't flash the old value for a frame.
  // Dropped after a moment anyway: a commit the caller clamped back to the
  // value it already had never changes `value`.
  const [held, setHeld] = useState<number | null>(null);
  const releaseTimer = useRef<number | undefined>(undefined);
  useEffect(() => setHeld(null), [value]);
  useEffect(() => () => window.clearTimeout(releaseTimer.current), []);
  const releaseHeld = () => {
    window.clearTimeout(releaseTimer.current);
    releaseTimer.current = window.setTimeout(() => setHeld(null), HELD_RELEASE_MS);
  };

  const drag = useRef<{
    startX: number;
    startY: number;
    startValue: number;
    current: number;
    lastSteps: number;
    precise: boolean;
    wrap: VerticalWrapDrag | null;
  } | null>(null);
  const [dragging, setDragging] = useState(false);

  const isFocused = () => document.activeElement === inputRef.current;
  const locked = disabled || readOnly;

  function onPointerDown(e: React.PointerEvent<HTMLInputElement>) {
    if (locked || e.button !== 0 || isFocused()) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    const start = value ?? dragFrom ?? (Number.isFinite(min) ? min : 0);
    drag.current = {
      startX: e.clientX,
      startY: e.clientY,
      startValue: start,
      current: start,
      lastSteps: 0,
      precise: e.shiftKey,
      wrap: null,
    };
  }

  function onPointerMove(e: React.PointerEvent<HTMLInputElement>) {
    const d = drag.current;
    if (!d) return;
    if (!d.wrap) {
      if (Math.hypot(e.clientX - d.startX, e.clientY - d.startY) < DRAG_THRESHOLD_PX) return;
      window.clearTimeout(releaseTimer.current);
      d.wrap = new VerticalWrapDrag(d.startY);
      setDragging(true);
    }
    const y = d.wrap.update(e.clientY);

    // Rebase on a Shift change mid-drag, so the value continues from where
    // it is instead of jumping to the other rate's reading.
    if (e.shiftKey !== d.precise) {
      d.startY = y;
      d.startValue = d.current;
      d.lastSteps = 0;
      d.precise = e.shiftKey;
    }

    const unit = d.precise && fineStep !== undefined ? fineStep : step;
    const px = d.precise && fineStep === undefined ? DRAG_PX_PER_STEP * PRECISE_DRAG_MULTIPLIER : DRAG_PX_PER_STEP;
    const steps = Math.round((d.startY - y) / px);
    if (steps === d.lastSteps) return;
    d.lastSteps = steps;
    const next = normalize(d.startValue + steps * unit);
    if (next === d.current) return;
    d.current = next;
    setHeld(next);
    onChange?.(next);
  }

  function endDrag(e: React.PointerEvent<HTMLInputElement>, released: boolean) {
    const d = drag.current;
    if (!d) return;
    drag.current = null;
    const el = e.currentTarget;
    if (el.hasPointerCapture(e.pointerId)) el.releasePointerCapture(e.pointerId);
    if (d.wrap) {
      d.wrap.end();
      setDragging(false);
      if (d.current !== value) onCommit?.(d.current);
      releaseHeld();
    } else if (released) {
      el.focus();
      el.select();
    }
  }

  function onFocus(e: React.FocusEvent<HTMLInputElement>) {
    const t = show(held ?? value);
    focusText.current = t;
    setText(t);
    e.currentTarget.select();
  }

  function onBlur() {
    const typed = text;
    const dropped = discard.current;
    discard.current = false;
    setText(null);
    if (typed === null || dropped || typed === focusText.current) return;
    if (typed.trim() === "") {
      if (allowEmpty) onCommit?.(null);
      return;
    }
    const parsed = Number(typed);
    if (!Number.isFinite(parsed)) return;
    const next = normalize(parsed);
    setHeld(next);
    onChange?.(next);
    onCommit?.(next);
    releaseHeld();
  }

  function onKeyDown(e: React.KeyboardEvent<HTMLInputElement>) {
    // Keys belong to the field while typing: no canvas shortcuts, no menu
    // typeahead.
    e.stopPropagation();
    if (e.key === "Enter") {
      e.preventDefault();
      e.currentTarget.blur();
    } else if (e.key === "Escape") {
      e.preventDefault();
      discard.current = true;
      e.currentTarget.blur();
    } else if (e.key === "ArrowUp" || e.key === "ArrowDown") {
      e.preventDefault();
      const base = Number(text ?? "");
      const from = text !== null && text.trim() !== "" && Number.isFinite(base) ? base : (value ?? dragFrom ?? 0);
      const unit = e.shiftKey && fineStep !== undefined ? fineStep : step;
      setText(show(normalize(from + (e.key === "ArrowUp" ? unit : -unit))));
    }
  }

  return (
    <input
      ref={inputRef}
      id={id}
      type="text"
      inputMode="decimal"
      autoComplete="off"
      spellCheck={false}
      value={text ?? show(held ?? value)}
      placeholder={placeholder}
      disabled={disabled}
      readOnly={readOnly}
      title={title}
      aria-label={ariaLabel}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={(e) => endDrag(e, true)}
      // Capture lost without a pointerup: end the drag, as Knob.tsx does.
      onLostPointerCapture={(e) => endDrag(e, false)}
      // Stops the press from focusing or selecting: a click focuses on
      // release instead, a drag never does. Prevented here and not on
      // pointerdown, which would suppress this event and still focus.
      onMouseDown={(e) => {
        if (!locked && e.button === 0 && !isFocused()) e.preventDefault();
      }}
      onChange={(e) => setText(e.target.value)}
      onFocus={onFocus}
      onBlur={onBlur}
      onKeyDown={onKeyDown}
      className={`nodrag drag-number-input ${locked ? "" : "drag-number-input--draggable"} ${
        dragging ? "drag-number-input--dragging" : ""
      } ${className ?? ""}`}
      style={{ touchAction: "none" }}
    />
  );
}
