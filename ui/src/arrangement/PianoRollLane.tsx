/**
 * A Piano Roll lane in the Arrangement panel: a header row for the node,
 * then one note grid at the arrangement's own geometry, edited in place.
 *
 * The lane holds no clips, like an Audio Loop lane. The notes stay on the
 * node (data.notes) and every edit goes through setPianoRollNotes, so the
 * lane, the docked Piano Roll editor and the node card edit the same notes.
 * Having the lane puts the node in arrangement mode on the audio side: each
 * note plays once at its song beat, no pattern loop
 * (PianoRollProcessor::setArrangementMode).
 *
 * Gestures follow the panel's modifier convention: press empty space to add
 * a note (drag right for its length), drag a note to move it, drag an edge
 * to resize it, Shift+click removes, Alt+click cuts, Alt while dragging
 * ignores the grid. The pitch window fits the notes; Alt+wheel scrolls it.
 * A drag previews locally and commits once on release: one undo step.
 */
import { memo, useCallback, useEffect, useMemo, useRef, useState } from "react";
import { useGraphStore, type LoomNode } from "@/store";
import { PORT_COLORS } from "@/lib/portColors";
import type { MidiNoteDescriptor } from "@/types";
import { AUDIO_LOOP_HEADER_HEIGHT, type SnapGrid } from "@/arrangement/arrangementMath";
import { beginGesture } from "@/arrangement/gesture";
import {
  DEFAULT_VELOCITY_MIDI,
  MIN_NOTE_LENGTH_BEATS,
  PIANO_ROLL_MAX_NOTES,
  clamp,
  isBlackKey,
  isC,
  midiToNormalizedVelocity,
  normalizedToMidiVelocity,
  notesOverlap,
  pitchName,
  sameNote,
} from "@/nodes/pianoRollShared";

const MIN_ROWS = 24;      // two octaves, so an empty lane still has room
const FIT_PADDING = 3;    // empty rows kept above and below the notes
const EDGE_GRAB_PX = 5;
const NO_NOTES: MidiNoteDescriptor[] = [];

export interface PianoRollLaneProps {
  node: LoomNode | undefined;
  nodeId: number;
  label: string;
  groupPath: string;
  colour: string;
  collapsed: boolean;
  height: number;          // the note grid's height, laneHeight()
  pxPerBeat: number;
  grid: SnapGrid;
  onLabelPointerDown: (e: React.PointerEvent) => void;
  onResizePointerDown: (e: React.PointerEvent) => void;
  onToggleCollapsed: () => void;
  onContextMenu: (e: React.MouseEvent) => void;
}

interface PitchWindow {
  top: number;   // highest pitch shown
  rows: number;
}

// The notes' pitch span plus padding, at least MIN_ROWS, inside 0..127.
function fitPitchWindow(notes: MidiNoteDescriptor[]): PitchWindow {
  let lo = 127;
  let hi = 0;
  for (const n of notes) {
    lo = Math.min(lo, n.pitch);
    hi = Math.max(hi, n.pitch);
  }
  if (notes.length === 0) {
    lo = 60;
    hi = 60;
  }
  lo -= FIT_PADDING;
  hi += FIT_PADDING;
  const rows = Math.min(128, Math.max(MIN_ROWS, hi - lo + 1));
  const extra = rows - (hi - lo + 1);
  const top = hi + Math.ceil(extra / 2);
  return { top: clamp(top, rows - 1, 127), rows };
}

// Every note squeezed into the header row: what a collapsed lane shows.
const Overview = memo(function Overview({ notes, pxPerBeat }: { notes: MidiNoteDescriptor[]; pxPerBeat: number }) {
  if (notes.length === 0) return null;
  let lo = 127;
  let hi = 0;
  for (const n of notes) {
    lo = Math.min(lo, n.pitch);
    hi = Math.max(hi, n.pitch);
  }
  const span = Math.max(1, hi - lo);
  return (
    <>
      {notes.map((n) => (
        <div
          key={`${n.pitch}:${n.startBeat}`}
          className="arrangement-piano-roll__overview-note"
          style={{
            left: n.startBeat * pxPerBeat,
            width: Math.max(1, n.lengthBeats * pxPerBeat),
            top: `calc(3px + (100% - 8px) * ${(hi - n.pitch) / span})`,
          }}
        />
      ))}
    </>
  );
});

type DragMode = "move" | "resize-start" | "resize-end";

const NoteBody = memo(function NoteBody({
  note,
  top,
  rowPx,
  pxPerBeat,
  onPointerDown,
}: {
  note: MidiNoteDescriptor;
  top: number;
  rowPx: number;
  pxPerBeat: number;
  onPointerDown: (e: React.PointerEvent, note: MidiNoteDescriptor, mode: DragMode) => void;
}) {
  const width = Math.max(3, note.lengthBeats * pxPerBeat);
  return (
    <div
      className="arrangement-piano-roll__note"
      style={{
        left: note.startBeat * pxPerBeat,
        top: (top - note.pitch) * rowPx,
        width,
        height: Math.max(2, rowPx),
        ["--arrangement-piano-roll-velocity" as string]: String(note.velocity),
      }}
      onPointerDown={(e) => {
        const offset = e.clientX - e.currentTarget.getBoundingClientRect().left;
        const edge = Math.min(EDGE_GRAB_PX, width / 4);
        const mode: DragMode = offset <= edge ? "resize-start" : offset >= width - edge ? "resize-end" : "move";
        onPointerDown(e, note, mode);
      }}
      title={`${pitchName(note.pitch)} at beat ${note.startBeat.toFixed(2)}, ${note.lengthBeats.toFixed(2)} beats, velocity ${normalizedToMidiVelocity(
        note.velocity
      )}. Shift+click to remove, Alt+click to cut.`}
    />
  );
});

export function PianoRollLane(props: PianoRollLaneProps) {
  const { node, nodeId, label, groupPath, colour, collapsed, height, pxPerBeat, grid } = props;
  const commitNotes = useGraphStore((s) => s.setPianoRollNotes);
  const notes = node?.data.notes ?? NO_NOTES;
  const patternLengthBeats = node?.data.patternLengthBeats ?? 8;
  const fullName = `${groupPath ? groupPath + " / " : ""}${label}`;

  // The pitch window: fitted to the committed notes, so it holds still
  // through a drag, then shifted by Alt+wheel.
  const fit = useMemo(() => fitPitchWindow(notes), [notes]);
  const fitRef = useRef(fit);
  fitRef.current = fit;
  const [shift, setShift] = useState(0);
  const top = clamp(fit.top + shift, fit.rows - 1, 127);
  const rows = fit.rows;
  const bottom = top - rows + 1;
  const rowPx = height / rows;

  // A note being moved or resized (`identity` is its committed key), or
  // one being drawn (`identity` null).
  const [preview, setPreview] = useState<{ identity: MidiNoteDescriptor | null; note: MidiNoteDescriptor } | null>(null);

  const cellsRef = useRef<HTMLDivElement>(null);
  const cleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => cleanupRef.current?.(), []);

  // Alt+wheel scrolls the pitch window. Native and non-passive, and it
  // stops the event before the timeline's own wheel handler sees it.
  useEffect(() => {
    const el = cellsRef.current;
    if (!el) return;
    function onWheel(e: WheelEvent) {
      if (!e.altKey) return;
      e.preventDefault();
      e.stopPropagation();
      const delta = e.deltaY !== 0 ? e.deltaY : e.deltaX;
      // Kept inside 0..127, so scrolling back after hitting an end responds at once.
      setShift((s) => {
        const f = fitRef.current;
        return clamp(f.top + s + (delta < 0 ? 1 : -1), f.rows - 1, 127) - f.top;
      });
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => el.removeEventListener("wheel", onWheel);
  }, [collapsed]);

  const beatAt = useCallback(
    (clientX: number) => {
      const el = cellsRef.current;
      if (!el) return 0;
      return Math.max(0, (clientX - el.getBoundingClientRect().left) / pxPerBeat);
    },
    [pxPerBeat]
  );

  const pitchAt = useCallback(
    (clientY: number) => {
      const el = cellsRef.current;
      if (!el) return top;
      return clamp(top - Math.floor((clientY - el.getBoundingClientRect().top) / rowPx), bottom, top);
    },
    [top, bottom, rowPx]
  );

  // `landed` replaces `original` (null for a new note); same-pitch notes it
  // now overlaps are dropped, as the docked editor does.
  function commitLanded(original: MidiNoteDescriptor | null, landed: MidiNoteDescriptor) {
    const kept = notes.filter((n) => !(original && sameNote(n, original)) && !notesOverlap(n, landed));
    void commitNotes(nodeId, [...kept, landed], patternLengthBeats);
  }

  function onGridPointerDown(e: React.PointerEvent) {
    if (e.button !== 0 || e.shiftKey || e.target !== e.currentTarget) return;
    e.stopPropagation();
    if (notes.length >= PIANO_ROLL_MAX_NOTES) return;
    const free = e.altKey;
    const anchor = beatAt(e.clientX);
    const start = free ? anchor : grid.floor(anchor);
    const pitch = pitchAt(e.clientY);
    const step = grid.stepAt(start);
    const make = (length: number): MidiNoteDescriptor => ({
      pitch,
      startBeat: start,
      lengthBeats: length,
      velocity: midiToNormalizedVelocity(DEFAULT_VELOCITY_MIDI),
    });
    let note = make(free ? Math.min(step, 1) : step);
    setPreview({ identity: null, note });

    cleanupRef.current = () => setPreview(null);
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const b = beatAt(ev.clientX);
        const end = ev.altKey ? b : grid.ceil(b);
        note = make(Math.max(ev.altKey ? MIN_NOTE_LENGTH_BEATS : step, end - start));
        setPreview({ identity: null, note });
      },
      () => {
        cleanupRef.current = null;
        setPreview(null);
        commitLanded(null, note);
      }
    );
  }

  const onNotePointerDown = (e: React.PointerEvent, original: MidiNoteDescriptor, mode: DragMode) => {
    if (e.button !== 0) return;
    e.stopPropagation();
    if (e.shiftKey) {
      void commitNotes(
        nodeId,
        notes.filter((n) => !sameNote(n, original)),
        patternLengthBeats
      );
      return;
    }
    const altAtPress = e.altKey;
    const end0 = original.startBeat + original.lengthBeats;
    let landed = original;

    cleanupRef.current = () => setPreview(null);
    beginGesture(
      e,
      (dx, dy, ev) => {
        const free = ev.altKey;
        const snap = (b: number) => (free ? b : grid.snap(b));
        if (mode === "move") {
          const start = Math.max(0, snap(original.startBeat + dx / pxPerBeat));
          const pitch = clamp(original.pitch - Math.round(dy / rowPx), bottom, top);
          landed = { ...original, startBeat: start, pitch };
        } else if (mode === "resize-end") {
          let end = snap(beatAt(ev.clientX));
          if (end <= original.startBeat + 1e-9) end = original.startBeat + Math.min(original.lengthBeats, grid.stepAt(original.startBeat));
          landed = { ...original, lengthBeats: Math.max(MIN_NOTE_LENGTH_BEATS, end - original.startBeat) };
        } else {
          let start = Math.max(0, snap(beatAt(ev.clientX)));
          if (start >= end0 - 1e-9) start = end0 - Math.min(original.lengthBeats, grid.stepAt(original.startBeat));
          landed = { ...original, startBeat: start, lengthBeats: end0 - start };
        }
        setPreview({ identity: original, note: landed });
      },
      (dragged, ev) => {
        cleanupRef.current = null;
        setPreview(null);
        if (!dragged) {
          if (!altAtPress) return;
          // Alt+click cuts the note in two at the snapped beat.
          const at = grid.snap(beatAt(ev.clientX));
          if (at <= original.startBeat + 1e-6 || at >= end0 - 1e-6) return;
          const head = { ...original, lengthBeats: at - original.startBeat };
          const tail = { ...original, startBeat: at, lengthBeats: end0 - at };
          void commitNotes(nodeId, [...notes.filter((n) => !sameNote(n, original)), head, tail], patternLengthBeats);
          return;
        }
        commitLanded(original, landed);
      }
    );
  };

  // Black-key stripes and C lines, one div per row that needs one.
  const rowStripes = useMemo(() => {
    const out: { pitch: number; black: boolean; c: boolean }[] = [];
    for (let p = top; p >= bottom; p--) if (isBlackKey(p) || isC(p)) out.push({ pitch: p, black: isBlackKey(p), c: isC(p) });
    return out;
  }, [top, bottom]);

  return (
    <div className={`arrangement-piano-roll ${collapsed ? "arrangement-piano-roll--collapsed" : ""}`}>
      <div className="arrangement-timeline__row arrangement-lane arrangement-audio-loop__header" style={{ height: AUDIO_LOOP_HEADER_HEIGHT }}>
        <div
          className="arrangement-timeline__label arrangement-lane__label"
          style={{ ["--arrangement-lane-color" as string]: colour }}
          onPointerDown={props.onLabelPointerDown}
          onContextMenu={props.onContextMenu}
          title={`${fullName}: click to select, drag to reorder. Its notes play once on the song timeline.`}
        >
          <button
            type="button"
            className="arrangement-lane__collapse"
            onPointerDown={(e) => e.stopPropagation()}
            onClick={props.onToggleCollapsed}
            title={collapsed ? "Show the notes" : "Hide the notes"}
          >
            <svg
              width="8"
              height="8"
              viewBox="0 0 8 8"
              className={`arrangement-lane__chevron ${collapsed ? "arrangement-lane__chevron--collapsed" : ""}`}
            >
              <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
            </svg>
          </button>
          <span className="arrangement-lane__tag" style={{ color: PORT_COLORS.midi }}>
            P
          </span>
          <span className="arrangement-lane__name">
            {groupPath && <span className="arrangement-lane__path">{groupPath} / </span>}
            {label}
            <span className="arrangement-audio-loop__count">
              {notes.length} note{notes.length === 1 ? "" : "s"}
            </span>
          </span>
          {!collapsed && (
            <div className="arrangement-lane__resize" onPointerDown={props.onResizePointerDown} title="Drag to resize the note grid" />
          )}
        </div>
        <div
          className="arrangement-lane__cells arrangement-audio-loop__overview"
          style={{ ["--arrangement-item-color" as string]: colour }}
        >
          <Overview notes={notes} pxPerBeat={pxPerBeat} />
        </div>
      </div>
      {!collapsed && (
        <div className="arrangement-timeline__row arrangement-lane arrangement-piano-roll__body" style={{ height }}>
          <div className="arrangement-timeline__label arrangement-piano-roll__keys" onContextMenu={props.onContextMenu}>
            {rowStripes
              .filter((r) => r.c)
              .map((r) => (
                <span key={r.pitch} className="arrangement-piano-roll__key-label" style={{ top: (top - r.pitch) * rowPx + rowPx / 2 }}>
                  {pitchName(r.pitch)}
                </span>
              ))}
          </div>
          <div
            ref={cellsRef}
            className="arrangement-lane__cells arrangement-piano-roll__grid"
            style={{ ["--arrangement-item-color" as string]: colour }}
            onPointerDown={onGridPointerDown}
            onContextMenu={props.onContextMenu}
            title="Click or drag to add a note. Drag a note to move it, its edge to resize it. Shift+click removes, Alt+click cuts, Alt+wheel scrolls the pitches."
          >
            {rowStripes.map((r) => (
              <div
                key={r.pitch}
                className={`arrangement-piano-roll__row ${r.black ? "arrangement-piano-roll__row--black" : ""} ${
                  r.c ? "arrangement-piano-roll__row--c" : ""
                }`}
                style={{ top: (top - r.pitch) * rowPx, height: rowPx }}
              />
            ))}
            {notes.map((n) =>
              preview?.identity && sameNote(n, preview.identity) ? null : (
                <NoteBody key={`${n.pitch}:${n.startBeat}`} note={n} top={top} rowPx={rowPx} pxPerBeat={pxPerBeat} onPointerDown={onNotePointerDown} />
              )
            )}
            {preview && (
              <div
                className="arrangement-piano-roll__note arrangement-piano-roll__note--preview"
                style={{
                  left: preview.note.startBeat * pxPerBeat,
                  top: (top - preview.note.pitch) * rowPx,
                  width: Math.max(3, preview.note.lengthBeats * pxPerBeat),
                  height: Math.max(2, rowPx),
                  ["--arrangement-piano-roll-velocity" as string]: String(preview.note.velocity),
                }}
              />
            )}
          </div>
        </div>
      )}
    </div>
  );
}
