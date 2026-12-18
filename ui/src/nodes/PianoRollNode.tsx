/**
 * Piano Roll node: a looping MIDI pattern source.
 * Click adds a note, drag sets its length.
 * Dragging a note moves it; its right edge resizes.
 * Shift+click removes. Other edits use the docked editor.
 *
 * Resizable with its own scrollbars.
 * Resize is one undo step; scroll saves without undo.
 * The playhead alone subscribes to ppqPosition.
 * The grid is one canvas, hit tested in JS.
 */
import { memo, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { NodeResizer, useReactFlow, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useIsOverview } from "@/OverviewContext";
import { tokenColor, tokenPx } from "@/live/overlay/slotStyle";
import { subscribeVizRescale } from "@/lib/viz/vizRescale";
import { NodeTitle, ParamCell, PortRow } from "@/nodes/DeviceNode";
import { DraftLengthField } from "@/lib/length/LengthField";
import { ArrangementBadge } from "@/arrangement/ArrangementBadge";
import {
  STEPS_PER_BEAT,
  STEP_LENGTH_BEATS,
  DEFAULT_VELOCITY_MIDI,
  pitchName,
  midiToNormalizedVelocity,
  normalizedToMidiVelocity,
  sameNote,
  notesOverlap,
  isBlackKey,
  isC,
  PianoRollPlayhead,
  PianoRollArmButton,
  usePianoRollInArrangement,
} from "@/nodes/pianoRollShared";
import { FULL_PITCHES, dragNotes, dropOverlaps, foldPitches, type DragMode } from "@/nodes/pianoRollEditorModel";
import { portsByDirection } from "@/lib/ports";
import { clamp } from "@/lib/math";
import type { MidiNoteDescriptor } from "@/types";

const CELL_PX = 12;
const PX_PER_BEAT = CELL_PX / STEP_LENGTH_BEATS;
// Mirrors the label column's `w-8` for playhead alignment.
const LABEL_WIDTH_PX = 32;
// Quiet time before saving scroll.
const SCROLL_SAVE_DEBOUNCE_MS = 250;
// Right-edge resize zone. Narrower notes only move.
const RESIZE_EDGE_PX = 4;
const MIN_RESIZABLE_PX = 8;

function PianoRollNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];
  const patternLengthBeats = data.patternLengthBeats ?? 8;
  const numSteps = Math.max(1, Math.round(patternLengthBeats * STEPS_PER_BEAT));
  // In the arrangement the pattern length is unused.
  const inArrangement = usePianoRollInArrangement(nodeId);

  const setPianoRollNotes = useGraphStore((s) => s.setPianoRollNotes);
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  // Drag deltas must be divided by canvas zoom.
  const { getZoom } = useReactFlow();

  // Preview of a note being drag-created.
  const [createPreview, setCreatePreview] = useState<MidiNoteDescriptor | null>(null);
  // The pattern mid move or resize.
  const [dragPreview, setDragPreview] = useState<MidiNoteDescriptor[] | null>(null);
  // Removes window listeners if unmounted mid-drag.
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  const isOverview = useIsOverview();
  const setPianoRollSize = useGraphStore((s) => s.setPianoRollSize);
  const setPianoRollScroll = useGraphStore((s) => s.setPianoRollScroll);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);
  const resizeStartPosition = useRef<{ x: number; y: number } | null>(null);

  const gridScrollRef = useRef<HTMLDivElement>(null);
  // Non-null means the user is scrolling now.
  // A ref, since the element dies before cleanup.
  const pendingScrollRef = useRef<{ x: number; y: number } | null>(null);
  const scrollSaveTimerRef = useRef<number | null>(null);
  const savedScrollX = data.pianoRollScrollX ?? 0;
  const savedScrollY = data.pianoRollScrollY ?? 0;

  // Fold hides empty rows. View state only.
  const [folded, setFolded] = useState(false);
  const pitches = useMemo(() => (folded ? foldPitches(notes) : FULL_PITCHES), [folded, notes]);
  const rowsRef = useRef({ pitches, notes });
  rowsRef.current = { pitches, notes };

  // Programmatic scrolls fire scroll events too. Those are not saved.
  const quietScrollRef = useRef<{ x: number; y: number } | null>(null);
  const scrollQuietly = useCallback((el: HTMLDivElement, x: number, y: number) => {
    el.scrollLeft = x;
    el.scrollTop = y;
    quietScrollRef.current = { x: el.scrollLeft, y: el.scrollTop };
  }, []);

  // Covers project loads and Overview copies.
  // Layout effect, so no unscrolled frame paints.
  // Saved Y of 0 means unscrolled: centre on notes.
  useLayoutEffect(() => {
    const el = gridScrollRef.current;
    if (!el || pendingScrollRef.current) return;
    const { pitches: ps, notes: ns } = rowsRef.current;
    scrollQuietly(el, savedScrollX, savedScrollY > 0 ? savedScrollY : centredScrollTop(ps, ns, el.clientHeight));
  }, [savedScrollX, savedScrollY, scrollQuietly]);

  const centreAfterFold = useRef(false);
  useLayoutEffect(() => {
    const el = gridScrollRef.current;
    if (!el || !centreAfterFold.current) return;
    centreAfterFold.current = false;
    el.scrollTop = centredScrollTop(pitches, notes, el.clientHeight);
  }, [pitches, notes]);

  const flushScrollSave = useCallback(() => {
    if (scrollSaveTimerRef.current !== null) window.clearTimeout(scrollSaveTimerRef.current);
    scrollSaveTimerRef.current = null;
    const pending = pendingScrollRef.current;
    pendingScrollRef.current = null;
    if (pending) void setPianoRollScroll(nodeId, pending.x, pending.y);
  }, [nodeId, setPianoRollScroll]);

  // Group entry unmounts, so flush the pending save.
  useEffect(() => flushScrollSave, [flushScrollSave]);

  function handleGridScroll(e: React.UIEvent<HTMLDivElement>) {
    const quiet = quietScrollRef.current;
    quietScrollRef.current = null;
    if (quiet && quiet.x === e.currentTarget.scrollLeft && quiet.y === e.currentTarget.scrollTop) {
      repaint();
      return;
    }
    pendingScrollRef.current = { x: e.currentTarget.scrollLeft, y: e.currentTarget.scrollTop };
    repaint();
    if (scrollSaveTimerRef.current !== null) window.clearTimeout(scrollSaveTimerRef.current);
    scrollSaveTimerRef.current = window.setTimeout(flushScrollSave, SCROLL_SAVE_DEBOUNCE_MS);
  }

  function changePatternLength(beats: number) {
    if (!Number.isFinite(beats) || beats <= 0) return;
    void setPianoRollNotes(nodeId, notes, beats);
  }

  // Drag sets length; a plain click adds one step.
  function beginNoteCreate(e: React.PointerEvent, pitch: number, step: number) {
    e.stopPropagation();
    e.preventDefault();
    const startClientX = e.clientX;
    const startBeat = step * STEP_LENGTH_BEATS;
    const defaultLength = Math.min(patternLengthBeats, STEP_LENGTH_BEATS);
    const maxLength = Math.max(defaultLength, patternLengthBeats - startBeat);
    let length = defaultLength;

    function snapBeats(beats: number): number {
      return Math.round(beats / STEP_LENGTH_BEATS) * STEP_LENGTH_BEATS;
    }

    function preview(): MidiNoteDescriptor {
      return { pitch, startBeat, lengthBeats: length, velocity: midiToNormalizedVelocity(DEFAULT_VELOCITY_MIDI) };
    }

    setCreatePreview(preview());

    function onMove(ev: PointerEvent) {
      const dxBeats = (ev.clientX - startClientX) / (PX_PER_BEAT * getZoom());
      length = clamp(snapBeats(defaultLength + dxBeats), defaultLength, maxLength);
      setCreatePreview(preview());
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setCreatePreview(null);
      const newNote = preview();
      void setPianoRollNotes(nodeId, [...notes.filter((n) => !notesOverlap(n, newNote)), newNote], patternLengthBeats);
    }

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  // Whole steps only, so off-grid notes keep their offset.
  function beginNoteDrag(e: React.PointerEvent, note: MidiNoteDescriptor, mode: DragMode) {
    e.stopPropagation();
    e.preventDefault();
    const startX = e.clientX;
    const startY = e.clientY;
    const ids = new Set([note.id ?? 0]);
    const rowOf = new Map<number, number>();
    pitches.forEach((p, i) => rowOf.set(p, i));
    const end = note.startBeat + note.lengthBeats;
    let preview: MidiNoteDescriptor[] | null = null;

    function onMove(ev: PointerEvent) {
      const zoom = getZoom();
      const dxBeats = (ev.clientX - startX) / (PX_PER_BEAT * zoom);
      let beats: number;
      if (mode === "move") {
        beats = Math.round(dxBeats / STEP_LENGTH_BEATS) * STEP_LENGTH_BEATS;
      } else {
        const snappedEnd = Math.round((end + dxBeats) / STEP_LENGTH_BEATS) * STEP_LENGTH_BEATS;
        const minEnd = note.startBeat + Math.min(note.lengthBeats, STEP_LENGTH_BEATS);
        beats = Math.max(minEnd, snappedEnd) - end;
      }
      const rows = mode === "move" ? Math.round((ev.clientY - startY) / (CELL_PX * zoom)) : 0;
      preview = beats === 0 && rows === 0 ? null : dragNotes(notes, ids, mode, { beats, rows }, pitches, rowOf, patternLengthBeats);
      setDragPreview(preview);
    }

    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      dragCleanupRef.current = null;
    }

    function onUp() {
      cleanup();
      setDragPreview(null);
      if (preview) void setPianoRollNotes(nodeId, dropOverlaps(preview, ids), patternLengthBeats);
    }

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    dragCleanupRef.current = cleanup;
  }

  // --- the grid: one canvas over the visible window ---
  // A long pattern costs only a node-sized bitmap.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const paintState = useRef({ notes, pitches, numSteps, createPreview });
  paintState.current = { notes: dragPreview ?? notes, pitches, numSteps, createPreview };
  const repaint = useCallback(() => {
    const canvas = canvasRef.current;
    const scroller = gridScrollRef.current;
    if (canvas && scroller) paintNodeGrid(canvas, scroller, paintState.current);
  }, []);
  useLayoutEffect(repaint, [repaint, notes, pitches, numSteps, createPreview, dragPreview]);
  useEffect(() => {
    const scroller = gridScrollRef.current;
    if (!scroller) return;
    const ro = new ResizeObserver(repaint);
    ro.observe(scroller);
    const unsub = subscribeVizRescale(repaint);
    return () => {
      ro.disconnect();
      unsub();
    };
  }, [repaint]);

  // Canvas zoom is divided out.
  function gridPoint(e: React.PointerEvent): { row: number; step: number; beat: number; inLabels: boolean } | null {
    const grid = canvasRef.current?.parentElement;
    if (!grid) return null;
    const r = grid.getBoundingClientRect();
    const zoom = grid.offsetWidth > 0 ? r.width / grid.offsetWidth : 1;
    const x = (e.clientX - r.left) / zoom;
    const y = (e.clientY - r.top) / zoom;
    const row = Math.floor(y / CELL_PX);
    if (row < 0 || row >= pitches.length) return null;
    const beat = (x - LABEL_WIDTH_PX) / PX_PER_BEAT;
    return { row, step: Math.floor((x - LABEL_WIDTH_PX) / CELL_PX), beat, inLabels: x < LABEL_WIDTH_PX };
  }

  function noteAt(pitch: number, beat: number): MidiNoteDescriptor | undefined {
    return notes.find((n) => n.pitch === pitch && beat >= n.startBeat && beat < n.startBeat + Math.max(n.lengthBeats, STEP_LENGTH_BEATS / 2));
  }

  function onResizeEdge(note: MidiNoteDescriptor, beat: number): boolean {
    const w = Math.max(2, note.lengthBeats * PX_PER_BEAT - 1);
    return w >= MIN_RESIZABLE_PX && (beat - note.startBeat) * PX_PER_BEAT >= w - RESIZE_EDGE_PX;
  }

  function onGridPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    const p = gridPoint(e);
    if (!p || p.inLabels || p.step < 0 || p.step >= numSteps) return;
    const pitch = pitches[p.row];
    const hit = noteAt(pitch, p.beat);
    if (hit) {
      if (e.shiftKey) {
        e.stopPropagation();
        removeNote(hit);
        return;
      }
      beginNoteDrag(e, hit, onResizeEdge(hit, p.beat) ? "resize-end" : "move");
      return;
    }
    beginNoteCreate(e, pitch, p.step);
  }

  function onGridPointerMove(e: React.PointerEvent) {
    const canvas = canvasRef.current;
    const p = gridPoint(e);
    if (!canvas || !p || p.inLabels) return;
    const pitch = pitches[p.row];
    const hit = noteAt(pitch, p.beat);
    const edge = hit !== undefined && onResizeEdge(hit, p.beat);
    const title = hit
      ? `${pitchName(hit.pitch)} @ beat ${hit.startBeat.toFixed(2)}, ${hit.lengthBeats.toFixed(2)} beats long, velocity ${normalizedToMidiVelocity(hit.velocity)}. Drag to move, drag the right edge to resize, Shift+click to remove.`
      : `${pitchName(pitch)} @ beat ${(Math.max(0, p.step) * STEP_LENGTH_BEATS).toFixed(2)}: click to add a note, drag to set its length`;
    if (canvas.title !== title) canvas.title = title;
    if (!dragCleanupRef.current) {
      const cursor = edge ? "ew-resize" : hit ? "move" : "";
      if (canvas.style.cursor !== cursor) canvas.style.cursor = cursor;
    }
  }
  function removeNote(note: MidiNoteDescriptor) {
    const next = notes.filter((n) => !sameNote(n, note));
    void setPianoRollNotes(nodeId, next, patternLengthBeats);
  }

  return (
    <>
      <NodeResizer
        minWidth={240}
        minHeight={190}
        maxWidth={4000}
        maxHeight={4000}
        // The Overview ignores resize changes and positions differ.
        isVisible={selected && !isOverview}
        handleClassName="node-resize-handle piano-roll-node__resize-handle"
        lineClassName="node-resize-line piano-roll-node__resize-line"
        onResizeStart={(_event, params) => {
          resizeStartPosition.current = { x: params.x, y: params.y };
        }}
        onResizeEnd={(_event, params) => {
          void setPianoRollSize(nodeId, params.width, params.height);

          // Top/left handles also move the node.
          const start = resizeStartPosition.current;
          resizeStartPosition.current = null;
          if (start != null && (start.x !== params.x || start.y !== params.y))
            void onNodeDragStop([{ nodeId: id, position: { x: params.x, y: params.y } }]);
        }}
      />
      <div
        className={`piano-roll-node node-box ${selected ? "node-box--selected" : ""}`}
      >
        <div className="piano-roll-node__header node-box__header">
          <NodeTitle
            nodeId={nodeId}
            name={data.name}
            fallback="Piano Roll"
            className="piano-roll-node__title"
          />
          {inArrangement && <ArrangementBadge nodeId={nodeId} />}
          <button
            type="button"
            onClick={() => {
              centreAfterFold.current = true;
              setFolded((f) => !f);
            }}
            aria-pressed={folded}
            className={chipButtonClass(folded ? "selected" : "neutral", "piano-roll-node__fold-button")}
            title={folded ? "Show every pitch row" : "Fold: hide rows with no notes"}
          >
            Fold
          </button>
          <PianoRollArmButton nodeId={nodeId} />
          <button
            type="button"
            onClick={() => openNodeEditor(nodeId, "pianoroll")}
            className={chipButtonClass("action", "piano-roll-node__edit-button")}
            title="Open the advanced piano-roll editor"
          >
            Edit
          </button>
        </div>

        <div className="piano-roll-node__ports node-box__ports">
          <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
          <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        </div>

        <div
          ref={gridScrollRef}
          onScroll={handleGridScroll}
          className="nodrag nopan nowheel piano-roll-node__grid-scroll"
        >
          <div className="piano-roll-node__grid" style={{ width: LABEL_WIDTH_PX + numSteps * CELL_PX, height: pitches.length * CELL_PX }}>
            <canvas
              ref={canvasRef}
              className="piano-roll-node__canvas"
              onPointerDown={onGridPointerDown}
              onPointerMove={onGridPointerMove}
            />
            <PianoRollPlayhead
              numSteps={numSteps}
              patternLengthBeats={patternLengthBeats}
              rowCount={pitches.length}
              cellPx={CELL_PX}
              labelWidthPx={LABEL_WIDTH_PX}
              oneShot={inArrangement}
            />
          </div>
        </div>

        {!inArrangement && (
          <div className="piano-roll-node__footer node-box__params">
            <ParamCell name="Length">
              <DraftLengthField beats={patternLengthBeats} onCommit={changePatternLength} min={STEP_LENGTH_BEATS} />
            </ParamCell>
          </div>
        )}
      </div>
    </>
  );
}

export const PianoRollNode = memo(PianoRollNodeImpl);

// Middle of the notes, else C3, at the view's middle.
function centredScrollTop(pitches: number[], notes: MidiNoteDescriptor[], viewH: number): number {
  let lo = 60;
  let hi = 60;
  if (notes.length > 0) {
    lo = Infinity;
    hi = -Infinity;
    for (const n of notes) {
      lo = Math.min(lo, n.pitch);
      hi = Math.max(hi, n.pitch);
    }
  }
  const mid = Math.round((lo + hi) / 2);
  const row = Math.max(0, pitches.findIndex((p) => p <= mid));
  return Math.max(0, row * CELL_PX + CELL_PX / 2 - viewH / 2);
}

// Editor colours: amber notes, key-shaded rows.
function paintNodeGrid(
  canvas: HTMLCanvasElement,
  scroller: HTMLDivElement,
  s: { notes: MidiNoteDescriptor[]; pitches: number[]; numSteps: number; createPreview: MidiNoteDescriptor | null }
): void {
  const gridW = LABEL_WIDTH_PX + s.numSteps * CELL_PX;
  const gridH = s.pitches.length * CELL_PX;
  const x0 = Math.min(scroller.scrollLeft, Math.max(0, gridW - 1));
  const y0 = Math.min(scroller.scrollTop, Math.max(0, gridH - 1));
  const w = Math.max(1, Math.min(scroller.clientWidth, gridW - x0));
  const h = Math.max(1, Math.min(scroller.clientHeight, gridH - y0));
  canvas.style.left = `${x0}px`;
  canvas.style.top = `${y0}px`;
  canvas.style.width = `${w}px`;
  canvas.style.height = `${h}px`;
  const zoom = canvas.offsetWidth > 0 ? canvas.getBoundingClientRect().width / canvas.offsetWidth : 1;
  const scale = Math.min(4, (window.devicePixelRatio || 1) * (zoom > 0 ? zoom : 1));
  const bw = Math.max(1, Math.round(w * scale));
  const bh = Math.max(1, Math.round(h * scale));
  if (canvas.width !== bw) canvas.width = bw;
  if (canvas.height !== bh) canvas.height = bh;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, bw, bh);
  ctx.setTransform(bw / w, 0, 0, bh / h, -x0 * (bw / w), -y0 * (bh / h));

  const firstRow = Math.max(0, Math.floor(y0 / CELL_PX));
  const lastRow = Math.min(s.pitches.length - 1, Math.floor((y0 + h) / CELL_PX));
  const gx = LABEL_WIDTH_PX;
  ctx.fillStyle = tokenColor("neutral-900");
  ctx.fillRect(x0, y0, w, h);
  for (let row = firstRow; row <= lastRow; row++) {
    const p = s.pitches[row];
    const y = row * CELL_PX;
    ctx.fillStyle = isBlackKey(p) ? tokenColor("neutral-950") : tokenColor("neutral-800", 0.5);
    ctx.fillRect(gx, y, gridW - gx, CELL_PX);
    ctx.fillStyle = tokenColor("neutral-800");
    ctx.fillRect(gx, y + CELL_PX - 1, gridW - gx, 1);
    if (isC(p)) {
      ctx.fillStyle = tokenColor("sky-400", 0.5);
      ctx.fillRect(gx, y, gridW - gx, 1);
    }
  }
  const firstStep = Math.max(0, Math.floor((x0 - gx) / CELL_PX));
  const lastStep = Math.min(s.numSteps, Math.ceil((x0 + w - gx) / CELL_PX));
  for (let step = firstStep; step <= lastStep; step++) {
    ctx.fillStyle = tokenColor(step % STEPS_PER_BEAT === 0 ? "neutral-700" : "neutral-800");
    ctx.fillRect(gx + step * CELL_PX, firstRow * CELL_PX, 1, (lastRow - firstRow + 1) * CELL_PX);
  }

  const rowOf = new Map<number, number>();
  s.pitches.forEach((p, i) => rowOf.set(p, i));
  const drawNote = (n: MidiNoteDescriptor, alpha: number) => {
    const row = rowOf.get(n.pitch);
    if (row === undefined || row < firstRow || row > lastRow) return;
    const x = gx + n.startBeat * PX_PER_BEAT;
    const nw = Math.max(2, n.lengthBeats * PX_PER_BEAT - 1);
    if (x > x0 + w || x + nw < x0) return;
    ctx.fillStyle = tokenColor("amber-500", alpha * (0.45 + 0.55 * n.velocity));
    ctx.fillRect(x, row * CELL_PX, nw, CELL_PX - 1);
    ctx.fillStyle = tokenColor("amber-300", alpha);
    ctx.fillRect(x, row * CELL_PX, nw, 1);
  };
  for (const n of s.notes) drawNote(n, 1);
  if (s.createPreview) drawNote(s.createPreview, 0.5);

  // Labels scroll with rows.
  ctx.fillStyle = tokenColor("neutral-900");
  ctx.fillRect(0, firstRow * CELL_PX, gx, (lastRow - firstRow + 1) * CELL_PX);
  ctx.font = `${tokenPx("font-size-xs") || 9}px ${getComputedStyle(document.documentElement).getPropertyValue("--loom-font-mono") || "monospace"}`;
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  for (let row = firstRow; row <= lastRow; row++) {
    const p = s.pitches[row];
    ctx.fillStyle = tokenColor(isC(p) ? "sky-400" : "neutral-500");
    ctx.fillText(pitchName(p), gx - 4, row * CELL_PX + CELL_PX / 2 + 0.5);
  }
}