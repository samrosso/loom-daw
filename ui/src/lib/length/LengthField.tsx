/**
 * LengthField — a three-segment Bars.Beat.16th control for picking a
 * musical length (pattern length, clip length, anything currently a raw
 * beat-count <input type="number">). Segmented like a DAW's own position/
 * length box (Ableton, Logic): each segment reads as a COUNT of that unit,
 * not a 1-indexed position, so "4.2.3" means "4 bars + 2 beats + 3
 * sixteenths," not "start at bar 4."
 *
 * Interaction mirrors lib/knob/Knob.tsx's own contract, so it feels like
 * every other control in the app: vertical drag on a segment changes that
 * segment's own unit (up = increase, Shift = finer), mouse wheel nudges by
 * one unit, right-click opens "Set Value…" for exact keyboard entry of the
 * whole length at once (as "bars.beat.16th", e.g. "4.2.3"). Unlike a knob's
 * continuous drag, a segment only ever holds whole units, so onChange fires
 * once per discrete step actually crossed rather than once per pixel — a
 * caller can wire it straight to a bridge call the same way the plain
 * number inputs it replaces already did, no local-state throttling needed.
 *
 * Canonical value is beats (float), matching patternLengthBeats/lengthBeats
 * everywhere else in the app — this component just knows how to split beats
 * into bars/beat/16th and back and offers three ways to edit that split
 * precisely, down to a single sixteenth.
 */
import { useCallback, useRef, useState } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { SIXTEENTHS_PER_BEAT, SIXTEENTHS_PER_BAR, SIXTEENTH_BEATS } from "./lengthUnits";
import { VerticalWrapDrag } from "@/lib/drag/wrapDrag";

function clamp(v: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, v));
}

function beatsToTicks(beats: number): number {
  return Math.round(beats / SIXTEENTH_BEATS);
}

function ticksToBeats(ticks: number): number {
  return ticks * SIXTEENTH_BEATS;
}

function decompose(ticks: number): { bars: number; beat: number; sixteenth: number } {
  const bars = Math.floor(ticks / SIXTEENTHS_PER_BAR);
  const rem = ticks - bars * SIXTEENTHS_PER_BAR;
  const beat = Math.floor(rem / SIXTEENTHS_PER_BEAT);
  const sixteenth = rem - beat * SIXTEENTHS_PER_BEAT;
  return { bars, beat, sixteenth };
}

// Pixel travel to move one unit of whichever segment is being dragged — same
// "hold Shift for finer control" precedent as Knob.tsx, just discrete (a
// step either happened or it hasn't) instead of a continuous fraction.
const DRAG_PX_PER_STEP = 10;
const PRECISE_DRAG_MULTIPLIER = 4;

type SegmentKind = "bars" | "beat" | "sixteenth";

const SEGMENTS: { kind: SegmentKind; label: string; unitTicks: number }[] = [
  { kind: "bars", label: "Bars", unitTicks: SIXTEENTHS_PER_BAR },
  { kind: "beat", label: "Beat", unitTicks: SIXTEENTHS_PER_BEAT },
  { kind: "sixteenth", label: "16th", unitTicks: 1 },
];

export interface LengthFieldProps {
  beats: number;
  onChange: (beats: number) => void;
  // Fires once when a drag/scroll gesture ends or a text edit commits —
  // optional, for a caller that wants to group several onChange calls into
  // one undo step the way ParamKnob's onCommit does. Omit to just use
  // onChange for everything, the way the plain number inputs this replaces
  // already did.
  onCommit?: (beats: number) => void;
  min?: number;
  max?: number;
  disabled?: boolean;
  className?: string;
}

export function LengthField({
  beats,
  onChange,
  onCommit,
  min = SIXTEENTH_BEATS,
  max = Infinity,
  disabled,
  className,
}: LengthFieldProps) {
  const minTicks = beatsToTicks(min);
  const maxTicks = Number.isFinite(max) ? beatsToTicks(max) : Infinity;
  const ticks = clamp(beatsToTicks(beats), minTicks, maxTicks);
  const { bars, beat, sixteenth } = decompose(ticks);

  const [dragging, setDragging] = useState<SegmentKind | null>(null);
  const dragState = useRef<{
    startY: number;
    startTicks: number;
    unitTicks: number;
    lastSteps: number;
    precise: boolean;
    wrap: VerticalWrapDrag;
  } | null>(null);

  const [editing, setEditing] = useState(false);
  const [editText, setEditText] = useState("");

  const commitTicks = useCallback(
    (nextTicks: number, isFinal: boolean) => {
      const next = clamp(nextTicks, minTicks, maxTicks);
      onChange(ticksToBeats(next));
      if (isFinal) onCommit?.(ticksToBeats(next));
    },
    [minTicks, maxTicks, onChange, onCommit]
  );

  const handlePointerDown = useCallback(
    (segment: (typeof SEGMENTS)[number]) => (e: React.PointerEvent<HTMLDivElement>) => {
      // Primary button only: right-click opens the type-a-value menu, and a
      // drag started under it could step the value. Same rule as Knob.tsx.
      if (disabled || e.button !== 0) return;
      e.currentTarget.setPointerCapture(e.pointerId);
      dragState.current = {
        startY: e.clientY,
        startTicks: ticks,
        unitTicks: segment.unitTicks,
        lastSteps: 0,
        precise: e.shiftKey,
        wrap: new VerticalWrapDrag(e.clientY),
      };
      setDragging(segment.kind);
    },
    [disabled, ticks]
  );

  const handlePointerMove = useCallback(
    (e: React.PointerEvent<HTMLDivElement>) => {
      const drag = dragState.current;
      if (!drag) return;
      const y = drag.wrap.update(e.clientY);

      // Rebase on a Shift transition mid-drag — same "continue smoothly from
      // exactly where the value is right now" rationale as Knob.tsx's own
      // handlePointerMove.
      if (e.shiftKey !== drag.precise) {
        drag.startY = y;
        drag.startTicks = drag.startTicks + drag.lastSteps * drag.unitTicks;
        drag.lastSteps = 0;
        drag.precise = e.shiftKey;
      }

      const pxPerStep = drag.precise ? DRAG_PX_PER_STEP * PRECISE_DRAG_MULTIPLIER : DRAG_PX_PER_STEP;
      const steps = Math.round((drag.startY - y) / pxPerStep);
      if (steps === drag.lastSteps) return;
      drag.lastSteps = steps;
      commitTicks(drag.startTicks + steps * drag.unitTicks, false);
    },
    [commitTicks]
  );

  const handlePointerUp = useCallback(
    (e: React.PointerEvent<HTMLDivElement>) => {
      const drag = dragState.current;
      if (!drag) return;
      if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
      drag.wrap.end();
      commitTicks(drag.startTicks + drag.lastSteps * drag.unitTicks, true);
      dragState.current = null;
      setDragging(null);
    },
    [commitTicks]
  );

  const handleWheel = useCallback(
    (segment: (typeof SEGMENTS)[number]) => (e: React.WheelEvent<HTMLDivElement>) => {
      if (disabled) return;
      e.preventDefault();
      const dir = e.deltaY < 0 ? 1 : -1;
      commitTicks(ticks + dir * segment.unitTicks, true);
    },
    [disabled, ticks, commitTicks]
  );

  const startEdit = useCallback(() => {
    if (disabled) return;
    setEditText(`${bars}.${beat}.${sixteenth}`);
    setEditing(true);
  }, [disabled, bars, beat, sixteenth]);

  const commitEdit = useCallback(() => {
    const parts = editText.split(".").map((p) => Number(p.trim()));
    if (parts.length > 0 && parts.every((p) => Number.isFinite(p))) {
      const [b = 0, bt = 0, s = 0] = parts;
      commitTicks(b * SIXTEENTHS_PER_BAR + bt * SIXTEENTHS_PER_BEAT + s, true);
    }
    setEditing(false);
  }, [editText, commitTicks]);

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild disabled={disabled}>
        <div
          className={`nodrag nowheel length-field ${disabled ? "length-field--disabled" : ""} ${
            dragging ? "length-field--dragging" : "length-field--idle"
          } ${className ?? ""}`}
          title={`${ticksToBeats(ticks).toFixed(2)} beats total`}
        >
          {editing ? (
            <input
              ref={(el) => el?.focus()}
              onFocus={(e) => e.currentTarget.select()}
              type="text"
              value={editText}
              onChange={(e) => setEditText(e.target.value)}
              onBlur={commitEdit}
              onKeyDown={(e) => {
                if (e.key === "Enter") {
                  e.preventDefault();
                  commitEdit();
                } else if (e.key === "Escape") {
                  e.preventDefault();
                  setEditing(false);
                }
                e.stopPropagation();
              }}
              className="length-field__edit-input"
              placeholder="bars.beat.16th"
            />
          ) : (
            SEGMENTS.map((segment, i) => {
              const partValue = segment.kind === "bars" ? bars : segment.kind === "beat" ? beat : sixteenth;
              return (
                <div
                  key={segment.kind}
                  onPointerDown={handlePointerDown(segment)}
                  onPointerMove={handlePointerMove}
                  onPointerUp={handlePointerUp}
                  // Capture lost without a pointerup: end the drag, as Knob.tsx does.
                  onLostPointerCapture={handlePointerUp}
                  onWheel={handleWheel(segment)}
                  title={`${segment.label} — drag or scroll to change, right-click to type a value`}
                  className={`length-field__segment ${
                    disabled
                      ? "length-field__segment--disabled"
                      : dragging === segment.kind
                        ? "length-field__segment--dragging"
                        : "length-field__segment--idle"
                  } ${i > 0 ? "length-field__segment--divided" : ""}`}
                  style={{ touchAction: "none" }}
                >
                  <span className="length-field__segment-value">{partValue}</span>
                </div>
              );
            })
          )}
        </div>
      </RadixContextMenu.Trigger>
      {!disabled && (
        <RadixContextMenu.Portal>
          {/* Same fix as lib/knob/Knob.tsx's Content: without this, Radix's
              post-close focus-return to the trigger blurs the "Set Value…"
              input right after startEdit mounts it, and commitEdit() on
              that blur closes it instantly. */}
          <RadixContextMenu.Content
            className="length-field__menu popup-surface popup-menu"
            onCloseAutoFocus={(e) => e.preventDefault()}
          >
            <RadixContextMenu.Item onSelect={startEdit} className="length-field__menu-item popup-surface__item">
              Set Value…
            </RadixContextMenu.Item>
          </RadixContextMenu.Content>
        </RadixContextMenu.Portal>
      )}
    </RadixContextMenu.Root>
  );
}
