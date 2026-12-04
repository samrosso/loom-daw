/**
 * Shared geometry/data helpers between the compact PianoRollNode (click to
 * add/remove a note, no dragging) and PianoRollEditor's advanced modal
 * (drag-to-move, drag-to-resize, a velocity lane) — both render the same
 * pitch x beat grid and must agree on note identity and the playhead's
 * position math, so that logic lives here once rather than risking the two
 * views drifting apart.
 */
import { memo, useEffect, useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame, type LiveSource } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import type { MidiNoteDescriptor } from "@/types";
import { formatPitch } from "@/lib/format";
import { useGraphStore } from "@/store";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";

export const STEPS_PER_BEAT = 4; // sixteenth notes at 4/4
export const STEP_LENGTH_BEATS = 1 / STEPS_PER_BEAT;
export const LOWEST_PITCH = 12; // C-1
export const HIGHEST_PITCH = 84; // C5 - six octaves
export const MIN_NOTE_LENGTH_BEATS = 0.0625; // a 64th note - matches the backend's own floor
export const DEFAULT_VELOCITY_MIDI = 100; // out of 127 - matches every other DAW's default
// PianoRollProcessor::maxNotes: the backend drops any note past it.
export const PIANO_ROLL_MAX_NOTES = 4096;

// PianoRollProcessor::armParamId, hand-synced.
export const PIANO_ROLL_ARM_PARAM_ID = 1;

/**
 * Arm for the Piano Roll's MIDI In (Piano Roll v2, D4 A). Armed, what is
 * played into the node while the transport runs is merged into the pattern
 * on stop or disarm. Unarmed, input only passes through.
 */
export function PianoRollArmButton({ nodeId, label = true }: { nodeId: number; label?: boolean }) {
  const armed = useGraphStore(
    (s) => (s.nodes.find((n) => Number(n.id) === nodeId)?.data.params.find((p) => p.id === PIANO_ROLL_ARM_PARAM_ID)?.value ?? 0) >= 0.5
  );
  const playing = useGraphStore((s) => s.isPlaying);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const state = recordArmState(armed, armed && playing);
  return (
    <RecordArmButton
      state={state}
      title={armed ? "Disarm. What was played is merged into the pattern" : "Arm: record what reaches MIDI In while the transport plays"}
      onClick={() => {
        const v = armed ? 0 : 1;
        setParamValueLive(nodeId, PIANO_ROLL_ARM_PARAM_ID, v);
        void setParamValue(nodeId, PIANO_ROLL_ARM_PARAM_ID, v);
      }}
    >
      {label ? (state === "recording" ? "Recording" : state === "armed" ? "Armed" : "Arm") : null}
    </RecordArmButton>
  );
}

/** True while `nodeId` has a Piano Roll lane in the arrangement. */
export function usePianoRollInArrangement(nodeId: number): boolean {
  return useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "pianoRoll" && l.nodeId === nodeId));
}

/**
 * The beats a Piano Roll shows: its pattern, or in arrangement mode the
 * song timeline, long enough for the song end and every note.
 */
export function usePianoRollTimelineBeats(nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number): number {
  const inArrangement = usePianoRollInArrangement(nodeId);
  const songEnd = useGraphStore((s) => s.arrangement.songEnd);
  if (!inArrangement) return patternLengthBeats;
  return Math.ceil(Math.max(songEnd, pianoRollNotesEndBeats(notes), 4));
}

/** Where the last note ends, in beats. */
export function pianoRollNotesEndBeats(notes: MidiNoteDescriptor[]): number {
  let end = 0;
  for (const n of notes) end = Math.max(end, n.startBeat + n.lengthBeats);
  return end;
}

// The box a node's step grid overflows into: PianoRollNode's grid scroll, or
// SequencerNode's step area once its pattern outgrows the viewport. The overlay
// clips the column to it, so a missing entry paints steps outside the node.
const SCROLL_HOST_SELECTOR = ".piano-roll-node__grid-scroll, .sequencer-node__step-area, .drum-pattern-node__grid-scroll";

const BLACK_KEY_PITCH_CLASSES = new Set([1, 3, 6, 8, 10]); // C#, D#, F#, G#, A#

export function pitchName(pitch: number): string {
  // Octave numbering matches the common DAW convention (Cubase, Logic,
  // Ableton, Pro Tools, Reason, Bitwig all default to this) where MIDI 60 -
  // universally "middle C" in pitch terms - is named "C3", not scientific
  // pitch notation's "C4". Getting this wrong previously meant clicking the
  // row labeled e.g. "C3" actually sent MIDI 48, a real octave under what
  // the label implied.
  return formatPitch(pitch);
}

// Used by both piano-roll views to shade a row like the key it corresponds
// to (white/black) and to draw a highlighted guide line at every C, so a
// six-octave grid stays readable without counting rows.
export function isBlackKey(pitch: number): boolean {
  return BLACK_KEY_PITCH_CLASSES.has(pitch % 12);
}

export function isC(pitch: number): boolean {
  return pitch % 12 === 0;
}

export function midiToNormalizedVelocity(midi: number): number {
  return midi / 127;
}

export function normalizedToMidiVelocity(velocity: number): number {
  return Math.round(velocity * 127);
}

export function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

export interface NoteKey {
  pitch: number;
  startBeat: number;
}

export function sameNote(a: NoteKey, b: NoteKey): boolean {
  return a.pitch === b.pitch && Math.abs(a.startBeat - b.startBeat) < 1e-6;
}

// Same pitch (a different pitch sounding at the same time is a chord, not an
// overlap) and overlapping [startBeat, startBeat + lengthBeats) ranges — used
// by PianoRollEditor to drop any note a move/resize/add lands on top of, since
// two notes at the same pitch overlapping in time isn't a state the advanced
// editor allows the user to create.
export function notesOverlap(a: MidiNoteDescriptor, b: MidiNoteDescriptor): boolean {
  return (
    a.pitch === b.pitch &&
    a.startBeat < b.startBeat + b.lengthBeats &&
    b.startBeat < a.startBeat + a.lengthBeats
  );
}

// Every pitch row from HIGHEST_PITCH down to LOWEST_PITCH, top to bottom.
export const ALL_PITCHES: number[] = (() => {
  const result: number[] = [];
  for (let p = HIGHEST_PITCH; p >= LOWEST_PITCH; p--) result.push(p);
  return result;
})();

// Fold: only the rows that hold at least one note, top to bottom. An empty
// pattern falls back to the full range, since a grid with no rows at all
// would leave nothing to click a first note into.
export function foldedPitches(notes: MidiNoteDescriptor[]): number[] {
  if (notes.length === 0) return ALL_PITCHES;
  const used = new Set(notes.map((n) => n.pitch));
  return ALL_PITCHES.filter((p) => used.has(p));
}

/**
 * The live playhead column, isolated in its own component so it's the only
 * part of either piano-roll view that follows the live `ppqPosition` — the
 * rest of a note grid (potentially thousands of step buttons) never re-renders
 * on that ~30Hz tick, and neither does this: the column is moved with a
 * transform through a ref, once per animation frame. Inside a graph canvas
 * (the node views) the column is painted on the live overlay instead, over a
 * static full-size placeholder; the docked editor has no overlay and keeps the
 * transform write. `cellPx`/`labelWidthPx`
 * are explicit (no defaults) since PianoRollNode and PianoRollEditor use
 * different cell sizes for the same underlying beat grid.
 */
function PianoRollPlayheadImpl({
  numSteps,
  patternLengthBeats,
  rowCount,
  cellPx,
  labelWidthPx,
  stepLengthBeats = STEP_LENGTH_BEATS,
  rowPx = cellPx,
  anchorPpq = 0,
  oneShot = false,
  stepNodeId,
}: {
  numSteps: number;
  patternLengthBeats: number;
  rowCount: number;
  cellPx: number;
  labelWidthPx: number;
  // Overridable so PianoRollEditor's adjustable grid resolution still lines
  // up the playhead column with the right step — PianoRollNode never passes
  // this and keeps the fixed sixteenth-note default.
  stepLengthBeats?: number;
  // A row's own height, if it differs from a step's width — PianoRollNode/
  // PianoRollEditor use square cells (cellPx does double duty for both) and
  // never pass this; SequencerNode's cells are wider than they are tall, so
  // it passes its own row height explicitly rather than the overlay coming
  // out only cellPx tall instead of the real row.
  rowPx?: number;
  // Sequencer-only (Source/Nodes/SequencerProcessor.h's own Trigger/
  // One-Shot DESIGN NOTE): the pattern-relative ppq offset every position
  // calculation there is measured from, and whether that node currently has
  // One-Shot checked. Both default to the pre-existing "always 0, always
  // Loop" shape, so PianoRollNode/PianoRollEditor — which have no anchor or
  // One-Shot concept — behave bit-identically without passing either.
  anchorPpq?: number;
  oneShot?: boolean;
  // Sequencer with a non-Forward Direction: the column follows the step the
  // processor reports (liveStore "sequencerSteps") instead of the time
  // position, which no longer says which step plays.
  stepNodeId?: number;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const lastStep = useRef(-1);
  // The column's box inside the part and the part's client size, in layout
  // px. Read once and kept: reading them per draw forced a layout of the
  // whole page on every frame that had moved anything (a node drag, a
  // knob), for every sequencer on the canvas. Dropped on scroll, resize and
  // any prop that moves the column.
  const geom = useRef<{ part: Element; partW: number; x: number; y: number; h: number; clipW: number; clipH: number } | null>(null);

  const slot = useLiveSlot({
    kind: "playhead.pianoRoll",
    sources:
      stepNodeId === undefined
        ? [{ channel: "transport", key: "ppqPosition" }]
        : [{ channel: "sequencerSteps", key: stepNodeId }],
    // A partial frame clears only the part's box, so the part must hold every
    // step. A column painted outside it would never clear, and the translucent
    // fill would build up to solid amber over the grid. In a scrolling grid the
    // part is the visible scroll box, since the grid itself overflows the node.
    parts: () => [ref.current?.closest(SCROLL_HOST_SELECTOR) ?? ref.current],
    bleed: 1,
    draw(ctx, [part]) {
      const step = currentStepFor(liveStore.get("transport", "ppqPosition") ?? 0);
      lastStep.current = step;
      const column = ref.current;
      if (step < 0 || part.w <= 0 || part.el === null || column === null) return;
      let g = geom.current;
      if (g === null || g.part !== part.el || g.partW !== part.w) {
        const portRect = part.el.getBoundingClientRect();
        const columnRect = column.getBoundingClientRect();
        const scale = part.w / portRect.width;
        g = {
          part: part.el,
          partW: part.w,
          x: (columnRect.left - portRect.left) * scale,
          y: (columnRect.top - portRect.top) * scale,
          h: columnRect.height * scale,
          clipW: part.el.clientWidth,
          clipH: part.el.clientHeight,
        };
        geom.current = g;
      }
      if (part.el !== column) {
        ctx.beginPath();
        ctx.rect(part.x, part.y, g.clipW, g.clipH);
        ctx.clip();
      }
      ctx.fillStyle = tokenColor("amber-400", 0.2);
      ctx.fillRect(part.x + g.x + step * cellPx, part.y + g.y, cellPx, g.h);
    },
    debug: () => lastStep.current,
  });
  const overlayActive = slot.active;
  const invalidateSlot = slot.invalidate;

  // The DOM path, for hosts with no overlay (the docked editor).
  const domSources: LiveSource[] =
    stepNodeId === undefined ? [{ channel: "transport", key: "ppqPosition" }] : [{ channel: "sequencerSteps", key: stepNodeId }];
  const redraw = useLiveFrame(overlayActive ? [] : domSources, () => {
    const el = ref.current;
    if (!el || overlayActive) return;
    const ppqPosition = liveStore.get("transport", "ppqPosition") ?? 0;
    const step = currentStepFor(ppqPosition);
    if (step < 0) {
      el.style.visibility = "hidden";
      return;
    }
    el.style.visibility = "visible";
    el.style.transform = `translateX(${step * cellPx}px)`;
  });
  // A changed pattern, anchor or cell size moves the column without a tick.
  useLayoutEffect(() => {
    geom.current = null;
    redraw();
    invalidateSlot();
  }, [redraw, invalidateSlot, anchorPpq, oneShot, patternLengthBeats, numSteps, stepLengthBeats, cellPx, rowPx, rowCount, labelWidthPx, stepNodeId]);
  // Scrolling moves the column inside its scroll box without a tick, and a
  // resize of either box can move it too.
  useEffect(() => {
    const column = ref.current;
    if (!overlayActive || column === null) return;
    const host = column.closest(SCROLL_HOST_SELECTOR);
    const moved = () => {
      geom.current = null;
      invalidateSlot();
    };
    const ro = new ResizeObserver(moved);
    ro.observe(column);
    if (host) ro.observe(host);
    host?.addEventListener("scroll", moved, { passive: true });
    return () => {
      ro.disconnect();
      host?.removeEventListener("scroll", moved);
    };
  }, [overlayActive, invalidateSlot]);

  function currentStepFor(ppqPosition: number): number {
    if (stepNodeId !== undefined) {
      const reported = liveStore.get("sequencerSteps", stepNodeId) ?? -1;
      return reported >= 0 && reported < numSteps ? reported : -1;
    }
    if (patternLengthBeats <= 0) return -1;
    const beatsSinceAnchor = ppqPosition - anchorPpq;

    // One-Shot never wraps: a pass before its own start, or past its own
    // length, means silence — hide the playhead rather than show a stale
    // step. Mirrors SequencerProcessor::processBlock's own isOneShot branch
    // exactly (beatsSincePass deliberately not clamped >= 0 there either).
    if (oneShot) {
      if (beatsSinceAnchor < 0 || beatsSinceAnchor >= patternLengthBeats) return -1;
      return Math.min(numSteps - 1, Math.floor(beatsSinceAnchor / stepLengthBeats));
    }

    const beatInPattern = ((beatsSinceAnchor % patternLengthBeats) + patternLengthBeats) % patternLengthBeats;
    return Math.min(numSteps - 1, Math.floor(beatInPattern / stepLengthBeats));
  }

  return (
    <div
      ref={ref}
      className={overlayActive ? "piano-roll-playhead piano-roll-playhead--slot" : "piano-roll-playhead"}
      style={{
        left: labelWidthPx,
        width: overlayActive ? numSteps * cellPx : cellPx,
        height: rowCount * rowPx,
        ...(overlayActive ? {} : { visibility: "hidden" }),
      }}
    />
  );
}
export const PianoRollPlayhead = memo(PianoRollPlayheadImpl);
