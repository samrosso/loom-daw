/**
 * A small, self-contained rotary knob primitive — no dependency beyond
 * React. Pure presentation + pointer-drag; a caller decides what a "value"
 * means (a plugin parameter, a project setting, anything numeric in a
 * min..max range) and how to label it — see ParamKnob (ui/src/nodes/
 * DeviceNode.tsx) for the DAW-parameter-specific wrapper around this.
 *
 * Interaction is vertical-drag-to-adjust (drag up = increase), the standard
 * DAW knob gesture — not radial/angle-tracking, which is fiddly with a
 * mouse and isn't how any real DAW's knobs behave. Two-phase like the
 * slider this replaces: onChange fires continuously while dragging for
 * live visual feedback, onCommit fires once on release. Alt+wheel also
 * adjusts the value (Shift for fine), committing once the wheel is still.
 *
 * Precise numeric entry: dragging is fine for "roughly there" but no drag
 * gesture can reliably land on an exact value (e.g. "-6.00 dB" or "440.0
 * Hz") — so the knob also supports typing one in directly, two ways: the
 * keyboard shortcut Enter while the knob has focus (it's a real tab-
 * stop, tabIndex=0, for this reason), or "Set Value…" in its right-click
 * context menu (nested Radix ContextMenu.Root/Trigger — Radix resolves a
 * right-click to whichever Root is innermost, so this correctly takes
 * priority over the app-wide canvas one in ContextMenu.tsx even though a
 * knob always lives inside a node inside that outer Root).
 *
 * The knob itself never turns into a text input — both entry points just
 * call the required `onRequestEdit` prop and leave the SVG dial exactly as
 * it was. The actual text box is the caller's job, rendered wherever that
 * caller already shows the knob's live numeric readout (right next to/
 * under the dial, never over it) — see the `useNumericValueEdit` hook and
 * `KnobValueText` helper exported below, which every call site in this repo
 * uses to do that with the same local-state-then-commit-on-blur/Enter,
 * cancel-on-Escape shape this file used to own directly.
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

// Modulation ring: a purple arc just outside the track, from the lowest to
// the highest value modulation can reach, with the live dot riding on it.
// A translucent wedge on the track itself spans base to live value, so the
// motion reads even where the dot is small. The ring fills the knob's 3px
// margin; the dot and its halo overflow it by about 4px, hence the SVG's
// visible overflow and the slot's bleed.
const MOD_RING_GAP = 2.6; // ring radius beyond the track's centerline
const MOD_RING_WIDTH = 2;
const MOD_DOT_RADIUS = 2.4;
const MOD_HALO_RADIUS = 3.5;
const MOD_HALO_OPACITY = 0.35;
const MOD_WEDGE_OPACITY = 0.55;
const MOD_DOT_BLEED = 4;

// Canvas angles start at 3 o'clock; this file's start at 12.
function canvasRadians(angleDeg: number): number {
  return ((angleDeg - 90) * Math.PI) / 180;
}

const START_ANGLE = -135; // degrees, 0 = straight up, clockwise positive
const SWEEP_DEGREES = 270;
const DRAG_RANGE_PX = 150; // vertical pixels to sweep the full min..max range
// Held while dragging (any modifier key works cross-platform — Shift is the
// one every OS leaves free) for fine adjustment: the same DRAG_RANGE_PX
// sweep is stretched over this many times the pixel travel, so a given
// mouse movement moves the value proportionally less.
const PRECISE_DRAG_MULTIPLIER = 6;
// Alt+wheel: one standard notch (deltaY 100) moves this fraction of the
// range; Shift divides it by PRECISE_DRAG_MULTIPLIER, same as a drag.
const WHEEL_NOTCH_FRACTION = 0.02;
const WHEEL_NOTCH_DELTA = 100;
// The wheel has no release event: commit once it has been still this long.
const WHEEL_COMMIT_DELAY_MS = 350;

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

// A `logarithmic` knob still spans [min, max] but sweeps the value
// exponentially rather than proportionally — matching how audio ears/eyes
// perceive volume (dB) and frequency (octaves): most of the pixel travel
// goes to the low end, where small absolute changes matter most. True
// log() is undefined at 0, which real ranges hit constantly (a 0..1 linear-
// amplitude Gain param bottoms out at exact silence) — LOG_FLOOR_RATIO
// substitutes a small positive floor as log-space's effective zero, while
// fraction 0 still snaps to the range's real `min` so the knob can still
// reach true silence/off.
//
// The floor is expressed as a dB span rather than a raw ratio: a param
// whose range starts at 0 (Gain/Level/"...Gain" — see ParamDescriptor::
// logarithmic, Source/Graph/GraphTypes.h, which decides which params get
// the `logarithmic` prop below) has no dB reference of its own to skew
// against, so this is the total sweep the *whole* knob rotation covers
// below `max`, tuned by ear rather than derived from anything. This exact
// -30dB floor is also reproduced server-side, in Source/Graph/
// ModulationRouter.cpp, so a Control-rate modulation route sweeps the same
// curve this knob visually draws — see that file's own comment. An earlier
// version used a fixed
// ~-60dB floor, which sounds "broken" on a gain/volume knob: since the
// sweep is linear in dB, the first half of the rotation only ever covers
// -60dB..-30dB (inaudibly quiet throughout), and every perceptible change
// gets squeezed into the top half. -30dB spreads the audible range across
// the knob's full travel instead.
const LOG_FLOOR_DB = -30;
const LOG_FLOOR_RATIO = Math.pow(10, LOG_FLOOR_DB / 20);

function logFloor(min: number, max: number): number {
  return min > 0 ? min : max * LOG_FLOOR_RATIO;
}

// Exported for the arrangement's automation lanes, which draw in this same space.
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
  // See valueToFraction/fractionToValue above — sweeps the drag/arc
  // exponentially instead of proportionally, for volume/frequency-shaped
  // parameters. Defaults to linear (existing behavior) when omitted.
  logarithmic?: boolean;
  // Double-click snaps straight to this value (both onChange and onCommit
  // fire, same as a completed drag) — omit to leave double-click a no-op,
  // for a caller with no meaningful "default" to offer (e.g. a stepped
  // param's knob doesn't exist; a bipolar modulation-amount knob passes 0).
  defaultValue?: number;
  // Modulation system: when set, draws a dot on the ring at the live
  // post-modulation value (base + every wired Control edge's contribution)
  // of this live-store key (`${nodeId}:${paramId}` in the modulatedValues
  // channel), and a translucent wedge on the track from `value` to it -
  // distinct from `value` (the base, which is all dragging this knob ever
  // changes) and from the arc/pointer those continue to represent. Both
  // move by overlay paints or attribute writes from the live store, so a
  // modulated knob costs no React render per tick; they stay hidden until
  // the first value for the key arrives. Omit for a knob with nothing
  // modulating it; see ParamKnob (DeviceNode.tsx) for where this is derived.
  modulatedKey?: string;
  // How far modulation can push this knob below and above `value`, as
  // [down, up] fractions of its travel (store.ts's modulationSpan). Drawn as
  // the purple ring the live dot rides on; omit or [0, 0] for no ring.
  modulationSpan?: readonly [number, number];
  // Quantizes drag/double-click output to the nearest multiple of `step`
  // (e.g. 1 for a whole-semitone transpose knob) — distinct from the
  // backend `stepped` concept (DeviceNode.tsx), which renders a dropdown of
  // named discrete choices instead of a knob. This stays a knob, just one
  // that can only land on integers; still a continuous param server-side.
  // Omit for unquantized (existing) behavior.
  step?: number;
  modulatedColor?: string;
  // Precise numeric entry — see this component's own top-of-file comment.
  // Called on Enter (while the knob has focus) and on the context menu's
  // "Set Value…"; the knob owns neither the edit state nor the text input
  // itself, both live with whichever caller-side value readout
  // useNumericValueEdit/KnobValueText (below) are wired into.
  onRequestEdit: () => void;
  // MIDI Learn (M-MIDI.3): when provided, adds a "MIDI Learn"/"Cancel MIDI
  // Learn" item to the right-click menu (label driven by `learning` below)
  // and toggles the current learn session for whatever param this knob
  // represents — the knob itself has no opinion on nodeId/paramId, same
  // division of responsibility as onRequestEdit above; see ParamKnob
  // (DeviceNode.tsx) for the actual node/param-aware wiring.
  onRequestMidiLearn?: () => void;
  // True while THIS knob is the current MIDI Learn target — draws a
  // pulsing amber ring so "listening for a message" reads as a distinct
  // state from dragging or the purple modulatedValue dot above.
  learning?: boolean;
  // Arrangement automation: when provided, adds "Add to Arrangement" /
  // "Remove from Arrangement" (label from `inArrangement`) to the menu.
  // Same division of responsibility as onRequestMidiLearn: ParamKnob
  // (DeviceNode.tsx) owns the node/param wiring.
  onToggleArrangement?: () => void;
  inArrangement?: boolean;
  // The value the arc grows from. Omitted, it grows from `min`. A bipolar
  // amount knob (modulation depth) passes 0 so its arc grows from 12 o'clock.
  arcOrigin?: number;
  // Extra right-click menu entries after the built-in ones.
  menuItems?: readonly { label: string; onSelect: () => void }[];
  // Quick action: Alt+click, or the U key while focused. Alt+click does not
  // start a drag. Used by the depth knob to flip uni/bipolar.
  onQuickToggle?: () => void;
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
}: KnobProps) {
  const [dragging, setDragging] = useState(false);

  // Automation record: while this knob's automation lane writes a take, its
  // live dot turns red. Red, not purple: purple is control and modulation.
  // The selector re-renders only when a take opens or closes, never per tick.
  const recording = useLiveSelector("recordingTakes", modulatedKey, (take) => take !== undefined);
  // The overlay canvas paints the dot, and a canvas cannot read a CSS
  // variable, so the token resolves here. accentHue is read only so a theme
  // change repaints.
  useGraphStore((s) => s.accentHue);
  const liveDotColor = recording ? tokenColor("red-400") : (modulatedColor ?? tokenColor("purple-400"));

  // Drag state lives in a ref, not the `value` prop, so onCommit always
  // reports the exact value this drag last computed — no dependency on the
  // caller having already re-rendered this component with it by pointerup.
  // Stored as a fraction (not raw value) so drag math is identical whether
  // the knob is linear or logarithmic — only fractionToValue's conversion
  // at the end differs. `precise` tracks whether Shift was held the last
  // time this fraction was rebased (see handlePointerMove) — needed to
  // detect the moment Shift is pressed/released mid-drag, not just its
  // current state.
  // `wrap` unwraps the pointer Y while the cursor wraps around the screen's
  // vertical edges (lib/drag/wrapDrag.ts), so a drag never runs out of room.
  const dragState = useRef<{
    startY: number;
    startFraction: number;
    lastValue: number;
    precise: boolean;
    wrap: VerticalWrapDrag;
  } | null>(null);

  const fraction = valueToFraction(value, min, max, logarithmic);
  const valueAngle = START_ANGLE + fraction * SWEEP_DEGREES;

  const cx = size / 2;
  const cy = size / 2;
  const r = size / 2 - 3;
  const strokeWidth = Math.max(2, size * 0.1);

  const trackPath = arcPath(cx, cy, r, START_ANGLE, START_ANGLE + SWEEP_DEGREES);
  const originAngle =
    arcOrigin === undefined ? START_ANGLE : START_ANGLE + valueToFraction(arcOrigin, min, max, logarithmic) * SWEEP_DEGREES;
  const valuePath = arcPath(cx, cy, r, Math.min(originAngle, valueAngle), Math.max(originAngle, valueAngle));
  const pointerInner = polarToCartesian(cx, cy, r * 0.35, valueAngle);
  const pointerOuter = polarToCartesian(cx, cy, r * 0.85, valueAngle);

  const modRingR = r + MOD_RING_GAP;
  const modLo = clamp(fraction + (modulationSpan?.[0] ?? 0), 0, 1);
  const modHi = clamp(fraction + (modulationSpan?.[1] ?? 0), 0, 1);
  const modRingPath = arcPath(cx, cy, modRingR, START_ANGLE + modLo * SWEEP_DEGREES, START_ANGLE + modHi * SWEEP_DEGREES);

  // Modulation system: the live dot on the ring and the wedge on the track,
  // both independent of the drag pointer above - see modulatedKey's comment.
  //
  // Inside a graph canvas both are painted on the live overlay (the knob's own
  // SVG is the slot's placeholder), so a modulated knob costs no DOM write per
  // tick. Outside one (an editor panel) they are SVG elements placed
  // imperatively: the live callback below writes the last value it saw, and
  // the layout effect re-places them when the base, range or size changes.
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
      const angle = START_ANGLE + valueToFraction(modulated, min, max, logarithmic) * SWEEP_DEGREES;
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
    const angle = START_ANGLE + valueToFraction(modulated, min, max, logarithmic) * SWEEP_DEGREES;
    const dot = polarToCartesian(cx, cy, modRingR, angle);
    dotEl.setAttribute("transform", `translate(${dot.x} ${dot.y})`);
    dotEl.setAttribute("visibility", "visible");
    wedgeEl.setAttribute("d", arcPath(cx, cy, r, Math.min(angle, valueAngle), Math.max(angle, valueAngle)));
    wedgeEl.setAttribute("visibility", "visible");
  }, [min, max, logarithmic, cx, cy, r, modRingR, valueAngle]);
  useLiveEffect("modulatedValues", modSlot.active ? undefined : modulatedKey, (modulated) => {
    modValueRef.current = modulated;
    placeModDot();
  });
  useLayoutEffect(placeModDot, [placeModDot]);

  const handlePointerDown = useCallback(
    (e: React.PointerEvent<SVGSVGElement>) => {
      // Primary button only: a right-click opens the context menu, and
      // starting a drag under it nudged the value and committed an edit.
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

      // Rebase the instant Shift's held state changes, rather than just
      // switching the divisor outright — otherwise the value would jump the
      // moment Shift is pressed/released mid-drag (same deltaY, suddenly
      // scaled differently). Rebasing means "continue smoothly from exactly
      // where the knob is right now, just at the new sensitivity."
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
    [max, min, logarithmic, step, onChange]
  );

  const handlePointerUp = useCallback(
    (e: React.PointerEvent<SVGSVGElement>) => {
      if (!dragState.current) return;
      if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
      dragState.current.wrap.end();
      onCommit?.(dragState.current.lastValue);
      dragState.current = null;
      setDragging(false);
    },
    [onCommit]
  );

  // Capture lost without a pointerup (pointercancel, alt-tab, a native
  // window grabbing the mouse): end the drag here too. Otherwise dragState
  // stayed set and plain hovering kept moving the value.
  const handleLostPointerCapture = handlePointerUp;

  // Alt+wheel adjusts the value. Native listener, not React's onWheel: that
  // one is passive, so it could not stop the canvas zoom or page scroll.
  // Plain wheel is left alone, so the canvas still zooms over a knob.
  // Props go through a ref so the listener attaches once.
  const wheelProps = useRef({ value, min, max, logarithmic, step, disabled, onChange, onCommit });
  wheelProps.current = { value, min, max, logarithmic, step, disabled, onChange, onCommit };
  // Ticks can land between renders, so the wheel tracks its own value
  // until the commit fires.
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
      // A coarse step can round a small move back to where it started.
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

  // Enter opens the same numeric-entry overlay as the context menu's "Set
  // Value…" — the knob needs to be a real tab-stop (tabIndex below) for this
  // to ever fire. Space/arrow keys are deliberately left alone: this is a
  // custom control, not a native <input type="range">, and inventing
  // arrow-key stepping here isn't something the user asked for.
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
          className={`nodrag knob ${disabled ? "knob--disabled" : dragging ? "knob--dragging" : "knob--idle"}`}
          style={{ touchAction: "none", overflow: "visible", ...(color === undefined ? null : { "--knob-color": color }) } as React.CSSProperties}
        >
          <path d={trackPath} className="knob__track" strokeWidth={strokeWidth} fill="none" strokeLinecap="round" />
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
          {/* Without this, Radix returns focus to the SVG trigger right after
              close, which blurs the "Set Value…" input onRequestEdit just
              mounted — commitEdit() fires on that blur and the input closes
              instantly. */}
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

// Precise numeric entry (see this file's top-of-file comment): the edit
// state and commit/cancel logic every Knob call site needs, factored out
// once rather than copied at each of the four call sites in this repo.
// `onChange`/`onCommit` are deliberately the exact same callbacks already
// passed to the Knob itself — a text-entry commit fires both, exactly like
// a completed drag does, so the live processor and the undo-tracked store
// commit both still happen on every edit, not just a visual-only update.
export interface NumericValueEdit {
  editing: boolean;
  editText: string;
  setEditText: (text: string) => void;
  startEdit: (currentValue: number) => void;
  commitEdit: () => void;
  cancelEdit: () => void;
}

// `scale` (lib/paramFormat.ts's paramEditScale) lets the field show and
// accept the displayed units, e.g. 35 for a 0.35 fraction shown as "35%".
// `min`/`max`/`startEdit`'s value stay in stored units either way.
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

// Drop-in replacement for a knob's own value-readout <span> — renders the
// ordinary read-only text until `edit.editing` flips true (via the paired
// Knob's onRequestEdit calling edit.startEdit), then swaps to exactly the
// text input the knob itself used to render inline over its own dial,
// same styling/keyboard handling, just relocated to wherever the caller
// already shows the value instead of covering the dial.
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
      type="number"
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
        // Stop React Flow / Canvas.tsx's own global keydown listener
        // (Ctrl+D, Delete, etc. — see Canvas.tsx's isTypingInInput guard,
        // which only covers <input>/<textarea> elements already mounted
        // when it reads the target) from also reacting to keystrokes meant
        // for this field.
        e.stopPropagation();
      }}
      className={`nodrag field-input knob__value-input ${className ?? ""}`}
      style={{ MozAppearance: "textfield" }}
    />
  );
}
