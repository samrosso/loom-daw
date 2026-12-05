/**
 * Rotary knob primitive: presentation and pointer drag only.
 * ParamKnob in DeviceNode.tsx adds the DAW parameter wiring.
 *
 * Vertical drag, up increases. Angle tracking is fiddly.
 * onChange fires while dragging, onCommit once on release.
 * Alt+wheel adjusts too, Shift for fine.
 *
 * Exact entry: Enter or "Set Value…" calls `onRequestEdit`.
 * The inner context menu wins over the canvas one.
 * The caller shows the input by its readout.
 * Use useNumericValueEdit and KnobValueText below.
 */
import { useCallback, useLayoutEffect, useRef, useState } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useLiveEffect, useLiveSelector } from "@/live/useLive";

import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import type { ValueScale } from "@/lib/paramFormat";
import { VerticalWrapDrag } from "@/lib/drag/wrapDrag";
import { tokenColor } from "@/live/overlay/slotStyle";
import { useGraphStore } from "@/store";

// Modulation ring: arc over the reachable range, live dot on it.
// A wedge on the track spans base to live value.
// The dot overflows the 3px margin by about 4px.
// Hence the SVG's visible overflow and the slot's bleed.
const MOD_RING_GAP = 2.6; // ring radius beyond the track's centerline
const MOD_RING_WIDTH = 2;
const MOD_DOT_RADIUS = 2.4;
const MOD_HALO_RADIUS = 3.5;
const MOD_HALO_OPACITY = 0.35;
const MOD_WEDGE_OPACITY = 0.55;
const MOD_DOT_BLEED = 4;

// Canvas angles start at 3 o'clock, ours at 12.
function canvasRadians(angleDeg: number): number {
  return ((angleDeg - 90) * Math.PI) / 180;
}

const START_ANGLE = -135; // degrees, 0 = straight up, clockwise positive
const SWEEP_DEGREES = 270;
const RING_START_ANGLE = -180;
const RING_SWEEP_DEGREES = 360;
const RING_STROKE = 1.5;
// Pointer travel before a clickable knob starts dragging.
const CLICK_SLOP_PX = 3;
const DRAG_RANGE_PX = 150; // vertical pixels to sweep the full min..max range
// Shift stretches the same drag over this many times the travel.
const PRECISE_DRAG_MULTIPLIER = 6;
// Alt+wheel: range fraction per notch of deltaY 100.
// Shift divides it by PRECISE_DRAG_MULTIPLIER.
const WHEEL_NOTCH_FRACTION = 0.02;
const WHEEL_NOTCH_DELTA = 100;
// The wheel has no release event: commit once it has been still this long.
const WHEEL_COMMIT_DELAY_MS = 350;

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

// A `logarithmic` knob sweeps exponentially, like hearing.
// log of 0 is undefined, so a floor stands in.
// Fraction 0 still snaps to the real `min`.
//
// The floor is in dB under `max`, tuned by ear.
// A -60dB floor wastes half the travel on near silence.
// ModulationRouter.cpp must use the same value, so routes match.
const LOG_FLOOR_DB = -30;
const LOG_FLOOR_RATIO = Math.pow(10, LOG_FLOOR_DB / 20);

function logFloor(min: number, max: number): number {
  return min > 0 ? min : max * LOG_FLOOR_RATIO;
}

// Exported for automation lanes, which share this space.
export function valueToFraction(value: number, min: number, max: number, logarithmic?: boolean): number {
  if (max <= min) return 0;
  if (!logarithmic) return clamp((value - min) / (max - min), 0, 1);
  const floor = logFloor(min, max);
  if (value <= floor) return 0;
  return clamp(Math.log(value / floor) / Math.log(max / floor), 0, 1);
}

export function fractionToValue(fraction: number, min: number, max: number, logarithmic?: boolean): number {
  if (!logarithmic) return min + fraction * (max - min);
  if (fraction <= 0) return min;
  const floor = logFloor(min, max);
  return floor * Math.pow(max / floor, fraction);
}

function quantize(value: number, step: number | undefined, min: number, max: number): number {
  if (!step) return value;
  return clamp(Math.round((value - min) / step) * step + min, min, max);
}

function polarToCartesian(cx: number, cy: number, r: number, angleDeg: number) {
  const angleRad = (angleDeg * Math.PI) / 180;
  return { x: cx + r * Math.sin(angleRad), y: cy - r * Math.cos(angleRad) };
}

function arcPath(cx: number, cy: number, r: number, startAngle: number, endAngle: number): string {
  if (endAngle <= startAngle) return "";
  const start = polarToCartesian(cx, cy, r, startAngle);
  const end = polarToCartesian(cx, cy, r, endAngle);
  const largeArcFlag = endAngle - startAngle > 180 ? 1 : 0;
  return `M ${start.x} ${start.y} A ${r} ${r} 0 ${largeArcFlag} 1 ${end.x} ${end.y}`;
}

export interface KnobProps {
  value: number;
  min: number;
  max: number;
  size?: number;
  color?: string;
  onChange: (value: number) => void;
  onCommit?: (value: number) => void;
  disabled?: boolean;
  // Exponential sweep for volume and frequency params. Default linear.
  logarithmic?: boolean;
  // Double-click snaps here, firing onChange and onCommit.
  // Omitted, double-click does nothing.
  defaultValue?: number;
  // Live store key `${nodeId}:${paramId}` in modulatedValues.
  // Draws a live dot, and a wedge from `value`.
  // Dragging only ever changes `value`, the base.
  // Updates cost no React render. Hidden until a value arrives.
  modulatedKey?: string;
  // Modulation reach as [down, up] travel fractions. Omit for no ring.
  modulationSpan?: readonly [number, number];
  // Snaps drag and double-click output to multiples of `step`.
  // Unlike backend `stepped` params, which render a dropdown.
  step?: number;
  modulatedColor?: string;
  // Called on Enter or "Set Value…". The caller owns the edit state.
  onRequestEdit: () => void;
  // Adds the MIDI Learn menu item, labelled by `learning`.
  // The caller owns nodeId and paramId.
  onRequestMidiLearn?: () => void;
  // This knob is the Learn target: pulsing amber ring.
  learning?: boolean;
  // Adds the arrangement menu item, labelled by `inArrangement`.
  onToggleArrangement?: () => void;
  inArrangement?: boolean;
  // Where the arc grows from, default `min`. Bipolar knobs pass 0.
  arcOrigin?: number;
  // Extra right-click menu entries after the built-in ones.
  menuItems?: readonly { label: string; onSelect: () => void }[];
  // Alt+click or U. Alt+click starts no drag.
  onQuickToggle?: () => void;
  // "ring": full circle, origin at 12 o'clock, `glyph` inside.
  variant?: "dial" | "ring";
  glyph?: React.ReactNode;
  // Small moves stay a click; a drag's click is cancelled.
  // Lets a wrapping Popover.Trigger open on click only.
  clickable?: boolean;
}

export function Knob({
  value,
  min,
  max,
  size = 28,
  color,
  onChange,
  onCommit,
  disabled,
  logarithmic,
  defaultValue,
  modulatedKey,
  modulationSpan,
  modulatedColor,
  step,
  onRequestEdit,
  onRequestMidiLearn,
  learning,
  onToggleArrangement,
  inArrangement,
  arcOrigin,
  menuItems,
  onQuickToggle,
  variant = "dial",
  glyph,
  clickable,
}: KnobProps) {
  const [dragging, setDragging] = useState(false);
  const ring = variant === "ring";
  const startAngle = ring ? RING_START_ANGLE : START_ANGLE;
  const sweep = ring ? RING_SWEEP_DEGREES : SWEEP_DEGREES;

  // The live dot turns red while this lane records.
  // Not purple: purple means control and modulation.
  // The selector re-renders only when a take opens or closes.
  const recording = useLiveSelector("recordingTakes", modulatedKey, (take) => take !== undefined);
  // A canvas can't read CSS variables. Resolve the token here.
  // accentHue is read only so theme changes repaint.
  useGraphStore((s) => s.accentHue);
  const liveDotColor = recording ? tokenColor("red-400") : (modulatedColor ?? tokenColor("purple-400"));

  // A ref, not the `value` prop. onCommit gets the exact last value.
  // Stored as a fraction, so linear and log drag identically.
  // `precise` detects Shift changing mid drag.
  // `wrap` unwraps pointer Y across the cursor wrap, see wrapDrag.ts.
  const dragState = useRef<{
    startY: number;
    startFraction: number;
    lastValue: number;
    precise: boolean;
    wrap: VerticalWrapDrag;
    moved: boolean;
  } | null>(null);
  const suppressClick = useRef(false);

  const fraction = valueToFraction(value, min, max, logarithmic);
  const valueAngle = startAngle + fraction * sweep;

  const cx = size / 2;
  const cy = size / 2;
  const r = ring ? size / 2 - RING_STROKE / 2 : size / 2 - 3;
  const strokeWidth = ring ? RING_STROKE : Math.max(2, size * 0.1);

  // A full-circle arc is degenerate. The ring draws a circle.
  const trackPath = ring ? "" : arcPath(cx, cy, r, startAngle, startAngle + sweep);
  const originAngle =
    arcOrigin === undefined ? startAngle : startAngle + valueToFraction(arcOrigin, min, max, logarithmic) * sweep;
  const valuePath = arcPath(cx, cy, r, Math.min(originAngle, valueAngle), Math.max(originAngle, valueAngle));
  const pointerInner = polarToCartesian(cx, cy, r * 0.35, valueAngle);
  const pointerOuter = polarToCartesian(cx, cy, r * 0.85, valueAngle);

  const modRingR = r + MOD_RING_GAP;
  const modLo = clamp(fraction + (modulationSpan?.[0] ?? 0), 0, 1);
  const modHi = clamp(fraction + (modulationSpan?.[1] ?? 0), 0, 1);
  const modRingPath = arcPath(cx, cy, modRingR, startAngle + modLo * sweep, startAngle + modHi * sweep);

  // Dot and wedge. Inside a graph canvas the live overlay paints them.
  // The SVG is then only the placeholder.
  // Elsewhere they are SVG elements written imperatively.
  // The layout effect repositions them on prop or size changes.
  const svgRef = useRef<SVGSVGElement>(null);
  const modSlot = useLiveSlot({
    kind: "knob.mod",
    sources: modulatedKey === undefined ? [] : [{ channel: "modulatedValues", key: modulatedKey }],
    parts: () => [svgRef.current],
    draw(ctx, [part]) {
      if (modulatedKey === undefined || part.w <= 0) return;
      const modulated = liveStore.get("modulatedValues", modulatedKey);
      if (modulated === undefined) return;
      const k = part.w / size;
      const ox = part.x + cx * k;
      const oy = part.y + cy * k;
      const angle = startAngle + valueToFraction(modulated, min, max, logarithmic) * sweep;
      ctx.strokeStyle = liveDotColor;
      if (Math.abs(angle - valueAngle) > 0.01) {
        ctx.beginPath();
        ctx.arc(ox, oy, r * k, canvasRadians(Math.min(angle, valueAngle)), canvasRadians(Math.max(angle, valueAngle)));
        ctx.globalAlpha = MOD_WEDGE_OPACITY;
        ctx.lineWidth = strokeWidth * k;
        ctx.lineCap = "butt";
        ctx.stroke();
      }
      const dot = polarToCartesian(cx, cy, modRingR, angle);
      const dx = part.x + dot.x * k;
      const dy = part.y + dot.y * k;
      ctx.beginPath();
      ctx.arc(dx, dy, MOD_HALO_RADIUS * k, 0, Math.PI * 2);
      ctx.globalAlpha = MOD_HALO_OPACITY;
      ctx.lineWidth = k;
      ctx.stroke();
      ctx.globalAlpha = 1;
      ctx.beginPath();
      ctx.arc(dx, dy, MOD_DOT_RADIUS * k, 0, Math.PI * 2);
      ctx.fillStyle = liveDotColor;
      ctx.fill();
      ctx.strokeStyle = tokenColor("neutral-900");
      ctx.stroke();
    },
    debug: () => (modulatedKey === undefined ? undefined : liveStore.get("modulatedValues", modulatedKey)),
    bleed: MOD_DOT_BLEED,
  }, modulatedKey !== undefined);
  const modInvalidate = modSlot.invalidate;
  useLayoutEffect(() => {
    modInvalidate();
  }, [fraction, min, max, logarithmic, size, liveDotColor, modInvalidate]);
  const modDotRef = useRef<SVGGElement>(null);
  const modWedgeRef = useRef<SVGPathElement>(null);
  const modValueRef = useRef<number | undefined>(undefined);
  const placeModDot = useCallback(() => {
    const dotEl = modDotRef.current;
    const wedgeEl = modWedgeRef.current;
    if (dotEl === null || wedgeEl === null) return;
    const modulated = modValueRef.current;
    if (modulated === undefined) {
      dotEl.setAttribute("visibility", "hidden");
      wedgeEl.setAttribute("visibility", "hidden");
      return;
    }
    const angle = startAngle + valueToFraction(modulated, min, max, logarithmic) * sweep;
    const dot = polarToCartesian(cx, cy, modRingR, angle);
    dotEl.setAttribute("transform", `translate(${dot.x} ${dot.y})`);
    dotEl.setAttribute("visibility", "visible");
    wedgeEl.setAttribute("d", arcPath(cx, cy, r, Math.min(angle, valueAngle), Math.max(angle, valueAngle)));
    wedgeEl.setAttribute("visibility", "visible");
  }, [min, max, logarithmic, cx, cy, r, modRingR, valueAngle, startAngle, sweep]);
  useLiveEffect("modulatedValues", modSlot.active ? undefined : modulatedKey, (modulated) => {
    modValueRef.current = modulated;
    placeModDot();
  });
  useLayoutEffect(placeModDot, [placeModDot]);

  const handlePointerDown = useCallback(
    (e: React.PointerEvent<SVGSVGElement>) => {
      // Right-click must not drag: that nudged and committed a value.
      if (disabled || e.button !== 0) return;
      if (e.altKey && onQuickToggle) {
        e.preventDefault();
        onQuickToggle();
        return;
      }
      e.currentTarget.setPointerCapture(e.pointerId);
      dragState.current = {
        startY: e.clientY,
        startFraction: valueToFraction(value, min, max, logarithmic),
        lastValue: value,
        precise: e.shiftKey,
        wrap: new VerticalWrapDrag(e.clientY),
        moved: false,
      };
      setDragging(true);
    },
    [disabled, value, min, max, logarithmic, onQuickToggle]
  );

  const handlePointerMove = useCallback(
    (e: React.PointerEvent<SVGSVGElement>) => {
      const drag = dragState.current;
      if (!drag) return;
      const y = drag.wrap.update(e.clientY);
      if (!drag.moved) {
        if (clickable && Math.abs(y - drag.startY) < CLICK_SLOP_PX) return;
        drag.moved = true;
      }

      // Rebase when Shift changes, or the value jumps mid drag.
      if (e.shiftKey !== drag.precise) {
        drag.startY = y;
        drag.startFraction = valueToFraction(drag.lastValue, min, max, logarithmic);
        drag.precise = e.shiftKey;
      }

      const deltaY = drag.startY - y;
      const range = drag.precise ? DRAG_RANGE_PX * PRECISE_DRAG_MULTIPLIER : DRAG_RANGE_PX;
      const nextFraction = clamp(drag.startFraction + deltaY / range, 0, 1);
      const next = quantize(fractionToValue(nextFraction, min, max, logarithmic), step, min, max);
      drag.lastValue = next;
      onChange(next);
    },
    [max, min, logarithmic, step, onChange, clickable]
  );

  const handlePointerUp = useCallback(
    (e: React.PointerEvent<SVGSVGElement>) => {
      const drag = dragState.current;
      if (!drag) return;
      if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
      drag.wrap.end();
      if (!clickable || drag.moved) onCommit?.(drag.lastValue);
      suppressClick.current = !!clickable && drag.moved;
      dragState.current = null;
      setDragging(false);
    },
    [onCommit, clickable]
  );

  // Radix triggers skip their toggle on a prevented click.
  const handleClick = useCallback((e: React.MouseEvent<SVGSVGElement>) => {
    if (!suppressClick.current) return;
    suppressClick.current = false;
    e.preventDefault();
  }, []);

  // pointercancel or a lost grab gives no pointerup.
  // Without this, plain hover keeps moving the value.
  const handleLostPointerCapture = handlePointerUp;

  // A native listener: React's onWheel is passive.
  // It could not stop canvas zoom or page scroll.
  // Plain wheel still zooms. The ref lets it attach once.
  const wheelProps = useRef({ value, min, max, logarithmic, step, disabled, onChange, onCommit });
  wheelProps.current = { value, min, max, logarithmic, step, disabled, onChange, onCommit };
  // Ticks can land between renders, so track the value here.
  const wheelValue = useRef<number | null>(null);
  const wheelTimer = useRef(0);
  useLayoutEffect(() => {
    const el = svgRef.current;
    if (el === null) return;
    function onWheel(e: WheelEvent) {
      if (!e.altKey) return;
      const p = wheelProps.current;
      if (p.disabled || dragState.current) return;
      e.preventDefault();
      e.stopPropagation();
      // Chromium may turn Shift+wheel into deltaX.
      const delta = e.deltaY !== 0 ? e.deltaY : e.deltaX;
      if (delta === 0) return;
      const notches = -delta / WHEEL_NOTCH_DELTA;
      const perNotch = e.shiftKey ? WHEEL_NOTCH_FRACTION / PRECISE_DRAG_MULTIPLIER : WHEEL_NOTCH_FRACTION;
      const current = wheelValue.current ?? p.value;
      const startFraction = valueToFraction(current, p.min, p.max, p.logarithmic);
      const nextFraction = clamp(startFraction + notches * perNotch, 0, 1);
      let next = quantize(fractionToValue(nextFraction, p.min, p.max, p.logarithmic), p.step, p.min, p.max);
      // A coarse step can round a small move away.
      if (p.step && next === current) next = clamp(current + Math.sign(notches) * p.step, p.min, p.max);
      if (next === current) return;
      wheelValue.current = next;
      p.onChange(next);
      window.clearTimeout(wheelTimer.current);
      wheelTimer.current = window.setTimeout(() => {
        const committed = wheelValue.current;
        wheelValue.current = null;
        if (committed !== null) wheelProps.current.onCommit?.(committed);
      }, WHEEL_COMMIT_DELAY_MS);
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => {
      el.removeEventListener("wheel", onWheel);
      window.clearTimeout(wheelTimer.current);
      // Unmounted mid-gesture: still commit, or the change is never saved.
      const pending = wheelValue.current;
      wheelValue.current = null;
      if (pending !== null) wheelProps.current.onCommit?.(pending);
    };
  }, []);

  const handleDoubleClick = useCallback(() => {
    if (disabled || defaultValue === undefined) return;
    onChange(defaultValue);
    onCommit?.(defaultValue);
  }, [disabled, defaultValue, onChange, onCommit]);

  // Enter opens numeric entry. Space and arrows are deliberately unused.
  const handleKeyDown = useCallback(
    (e: React.KeyboardEvent<SVGSVGElement>) => {
      if (e.key === "Enter") {
        e.preventDefault();
        if (!disabled) onRequestEdit();
      } else if ((e.key === "u" || e.key === "U") && onQuickToggle && !e.ctrlKey && !e.metaKey && !e.altKey) {
        e.preventDefault();
        if (!disabled) onQuickToggle();
      }
    },
    [disabled, onRequestEdit, onQuickToggle]
  );

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild disabled={disabled}>
        <svg
          ref={svgRef}
          width={size}
          height={size}
          viewBox={`0 0 ${size} ${size}`}
          tabIndex={disabled ? undefined : 0}
          onPointerDown={handlePointerDown}
          onPointerMove={handlePointerMove}
          onPointerUp={handlePointerUp}
          onLostPointerCapture={handleLostPointerCapture}
          onDoubleClick={handleDoubleClick}
          onKeyDown={handleKeyDown}
          onClick={clickable ? handleClick : undefined}
          className={`nodrag knob${ring ? " knob--ring" : ""} ${disabled ? "knob--disabled" : dragging ? "knob--dragging" : "knob--idle"}`}
          style={{ touchAction: "none", overflow: "visible", ...(color === undefined ? null : { "--knob-color": color }) } as React.CSSProperties}
        >
          {ring ? (
            <circle cx={cx} cy={cy} r={r} className="knob__track" strokeWidth={strokeWidth} fill="none" />
          ) : (
            <path d={trackPath} className="knob__track" strokeWidth={strokeWidth} fill="none" strokeLinecap="round" />
          )}
          {valuePath !== "" && <path d={valuePath} className="knob__value" strokeWidth={strokeWidth} fill="none" strokeLinecap="round" />}
          {modulatedKey !== undefined && !modSlot.active && (
            <path
              ref={modWedgeRef}
              stroke={liveDotColor}
              strokeOpacity={MOD_WEDGE_OPACITY}
              strokeWidth={strokeWidth}
              fill="none"
              visibility="hidden"
            />
          )}
          {modRingPath !== "" && (
            <path d={modRingPath} className="knob__mod-ring" strokeWidth={MOD_RING_WIDTH} fill="none" strokeLinecap="round" />
          )}
          {learning && (
            <circle
              cx={cx}
              cy={cy}
              r={r + strokeWidth * 0.7}
              fill="none"
              strokeWidth={1.5}
              strokeDasharray="2,2"
              className="knob__learning-ring"
            />
          )}
          {ring ? (
            glyph
          ) : (
            <>
              <circle cx={cx} cy={cy} r={r * 0.55} className="knob__cap" />
              <line
                x1={pointerInner.x}
                y1={pointerInner.y}
                x2={pointerOuter.x}
                y2={pointerOuter.y}
                className="knob__value"
                strokeWidth={strokeWidth * 0.6}
                strokeLinecap="round"
              />
            </>
          )}
          {modulatedKey !== undefined && !modSlot.active && (
            <g ref={modDotRef} visibility="hidden">
              <circle r={MOD_HALO_RADIUS} fill="none" stroke={liveDotColor} strokeOpacity={MOD_HALO_OPACITY} strokeWidth={1} />
              <circle r={MOD_DOT_RADIUS} fill={liveDotColor} className="knob__mod-dot" strokeWidth={1} />
            </g>
          )}
        </svg>
      </RadixContextMenu.Trigger>
      {!disabled && (
        <RadixContextMenu.Portal>
          {/* Otherwise Radix refocuses the SVG after close.
              That blurs the new input, which commits and closes it. */}
          <RadixContextMenu.Content
            className="knob__menu popup-surface popup-menu"
            onCloseAutoFocus={(e) => e.preventDefault()}
          >
            <RadixContextMenu.Item onSelect={onRequestEdit} className="knob__menu-item popup-surface__item">
              Set Value…
            </RadixContextMenu.Item>
            {onRequestMidiLearn && (
              <RadixContextMenu.Item onSelect={onRequestMidiLearn} className="knob__menu-item popup-surface__item">
                {learning ? "Cancel MIDI Learn" : "MIDI Learn"}
              </RadixContextMenu.Item>
            )}
            {onToggleArrangement && (
              <RadixContextMenu.Item onSelect={onToggleArrangement} className="knob__menu-item popup-surface__item">
                {inArrangement ? "Remove from Arrangement" : "Add to Arrangement"}
              </RadixContextMenu.Item>
            )}
            {menuItems?.map((item) => (
              <RadixContextMenu.Item key={item.label} onSelect={item.onSelect} className="knob__menu-item popup-surface__item">
                {item.label}
              </RadixContextMenu.Item>
            ))}
          </RadixContextMenu.Content>
        </RadixContextMenu.Portal>
      )}
    </RadixContextMenu.Root>
  );
}

// Numeric entry state shared by every Knob call site.
// Pass the Knob's own onChange and onCommit.
// A typed value then updates audio and undo too.
export interface NumericValueEdit {
  editing: boolean;
  editText: string;
  setEditText: (text: string) => void;
  startEdit: (currentValue: number) => void;
  commitEdit: () => void;
  cancelEdit: () => void;
}

// `scale` from paramEditScale shows display units, like 35 for 0.35.
// `min`, `max` and `startEdit` stay in stored units.
export function useNumericValueEdit(
  min: number,
  max: number,
  onChange: (value: number) => void,
  onCommit?: (value: number) => void,
  scale?: ValueScale
): NumericValueEdit {
  const [editing, setEditing] = useState(false);
  const [editText, setEditText] = useState("");

  const startEdit = useCallback(
    (currentValue: number) => {
      const shown = scale ? scale.toDisplay(currentValue) : currentValue;
      setEditText(String(Math.round(shown * 100) / 100));
      setEditing(true);
    },
    [scale]
  );

  const commitEdit = useCallback(() => {
    const parsed = Number(editText);
    if (Number.isFinite(parsed)) {
      const next = clamp(scale ? scale.fromDisplay(parsed) : parsed, min, max);
      onChange(next);
      onCommit?.(next);
    }
    setEditing(false);
  }, [editText, min, max, onChange, onCommit, scale]);

  const cancelEdit = useCallback(() => setEditing(false), []);

  return { editing, editText, setEditText, startEdit, commitEdit, cancelEdit };
}

// Replaces the readout span, with a text input when editing.
export function KnobValueText({
  edit,
  className,
  children,
}: {
  edit: NumericValueEdit;
  className?: string;
  children: React.ReactNode;
}) {
  if (!edit.editing) {
    return <span className={className}>{children}</span>;
  }

  return (
    <input
      ref={(el) => el?.focus()}
      onFocus={(e) => e.currentTarget.select()}
      type="text"
      inputMode="decimal"
      spellCheck={false}
      value={edit.editText}
      onChange={(e) => edit.setEditText(e.target.value)}
      onBlur={edit.commitEdit}
      onKeyDown={(e) => {
        if (e.key === "Enter") {
          e.preventDefault();
          edit.commitEdit();
        } else if (e.key === "Escape") {
          e.preventDefault();
          edit.cancelEdit();
        }
        // Keeps React Flow and canvas shortcuts off these keystrokes.
        e.stopPropagation();
      }}
      className={`nodrag field-input knob__value-input ${className ?? ""}`}
    />
  );
}
