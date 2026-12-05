/**
 * Geometry and helpers shared by both piano roll views.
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
export const LOWEST_PITCH = 12; // C-1.
export const HIGHEST_PITCH = 84; // C5, six octaves.
export const MIN_NOTE_LENGTH_BEATS = 0.0625; // 64th, matches the backend floor.
export const DEFAULT_VELOCITY_MIDI = 100; // out of 127.
// PianoRollProcessor::maxNotes: the backend drops any note past it.
export const PIANO_ROLL_MAX_NOTES = 4096;

// PianoRollProcessor::armParamId, hand-synced.
export const PIANO_ROLL_ARM_PARAM_ID = 1;

/**
 * Arm for MIDI In. Takes merge on stop or disarm.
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

/** True with a Piano Roll lane. */
export function usePianoRollInArrangement(nodeId: number): boolean {
  return useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "pianoRoll" && l.nodeId === nodeId));
}

/** Pattern, or song length in arrangement mode. */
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

// Overlay clips to these boxes.
// A missing entry paints steps outside the node.
const SCROLL_HOST_SELECTOR = ".piano-roll-node__grid-scroll, .sequencer-node__step-area, .drum-pattern-node__grid-scroll";

const BLACK_KEY_PITCH_CLASSES = new Set([1, 3, 6, 8, 10]); // C#, D#, F#, G#, A#

export function pitchName(pitch: number): string {
  // MIDI 60 is "C3", the DAW convention, not C4.
  return formatPitch(pitch);
}

// Used for key row shading and C guide lines.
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

// Same pitch and overlapping time. Chords aren't overlaps.
export function notesOverlap(a: MidiNoteDescriptor, b: MidiNoteDescriptor): boolean {
  return (
    a.pitch === b.pitch &&
    a.startBeat < b.startBeat + b.lengthBeats &&
    b.startBeat < a.startBeat + a.lengthBeats
  );
}

// Every pitch row, top to bottom.
export const ALL_PITCHES: number[] = (() => {
  const result: number[] = [];
  for (let p = HIGHEST_PITCH; p >= LOWEST_PITCH; p--) result.push(p);
  return result;
})();

// Empty pattern keeps full range, so clicks work.
export function foldedPitches(notes: MidiNoteDescriptor[]): number[] {
  if (notes.length === 0) return ALL_PITCHES;
  const used = new Set(notes.map((n) => n.pitch));
  return ALL_PITCHES.filter((p) => used.has(p));
}

/**
 * Playhead column, isolated from the grid's renders.
 * Painted on the overlay in node views.
 * The docked editor writes a transform instead.
 * `cellPx` and `labelWidthPx` are required.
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
  // For the editor's adjustable resolution.
  stepLengthBeats?: number;
  // For SequencerNode's non-square cells.
  rowPx?: number;
  // Sequencer only: pattern anchor and One-Shot flag.
  anchorPpq?: number;
  oneShot?: boolean;
  // Non-Forward Direction: follow "sequencerSteps".
  stepNodeId?: number;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const lastStep = useRef(-1);
  // Cached: reading per draw forced page layout.
  // Dropped on scroll, resize or prop changes.
  const geom = useRef<{ part: Element; partW: number; x: number; y: number; h: number; clipW: number; clipH: number } | null>(null);

  const slot = useLiveSlot({
    kind: "playhead.pianoRoll",
    sources:
      stepNodeId === undefined
        ? [{ channel: "transport", key: "ppqPosition" }]
        : [{ channel: "sequencerSteps", key: stepNodeId }],
    // Part must hold every step, or fill accumulates.
    // Scrolling grids use the visible scroll box.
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

  // DOM path for the docked editor.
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
  // Pattern or size changes move it without ticks.
  useLayoutEffect(() => {
    geom.current = null;
    redraw();
    invalidateSlot();
  }, [redraw, invalidateSlot, anchorPpq, oneShot, patternLengthBeats, numSteps, stepLengthBeats, cellPx, rowPx, rowCount, labelWidthPx, stepNodeId]);
  // Scroll and resize move it without ticks.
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

    // One-Shot never wraps; hide outside the pass.
    // Mirrors the isOneShot branch in SequencerProcessor::processBlock.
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
