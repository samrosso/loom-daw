/**
 * The piano-roll node — M10. A looping MIDI pattern source
 * (Source/Nodes/PianoRollProcessor.h): one MIDI Out port, wired into a
 * hosted instrument plugin's MIDI In the same way any other edge connects
 * (GraphModel::wireLiveConnection's real MIDI-edge branch).
 *
 * Editing here is deliberately minimal — no inspector, no selection state:
 * clicking an empty grid cell adds a note at the default length/velocity
 * (STEP_LENGTH_BEATS / DEFAULT_VELOCITY_MIDI, pianoRollShared.tsx); dragging
 * right from an empty cell instead sets the new note's length, snapped to
 * the step grid. Shift+clicking an existing note removes it outright (the
 * app-wide "Shift+click removes" convention; a plain click does nothing). Anything
 * past that — moving a note, resizing it after creation, or editing its
 * velocity — is the "Edit" button's job: it
 * opens PianoRollEditor.tsx in the docked bottom panel (EditorPanel.tsx),
 * with real drag-to-move/resize and a velocity lane, over the same
 * underlying note list.
 *
 * The node itself is fixed-size-but-resizable (NodeResizer) with its own
 * internal scrollbars, rather than auto-growing to fit a potentially large
 * (six-octave x many-step) grid — see toFlowNode/refresh() in store.ts for
 * how its size survives a refetch. Size and grid scroll both persist with the
 * project: a resize commits on drag end as one undo step, a scroll commits
 * debounced with no undo step, so no scroll tick ever reaches the bridge.
 *
 * M10 polish: a translucent playhead column (PianoRollPlayhead,
 * pianoRollShared.tsx) tracks the transport's live position across the whole
 * pitch range, driven by the "transport-position" push event
 * (bridge.onTransportPosition, ~30Hz). It's its own component so it's the
 * only thing that re-subscribes to the store's ppqPosition slice — the rest
 * of this node never re-renders on that tick.
 *
 * Piano Roll v2 (D7 A): the grid is one canvas covering the visible window
 * (paintNodeGrid), hit tested in JS, in the editor's colours. Unfolded, the
 * rows fit the notes with an octave of room either side (fittedPitches).
 */
import { memo, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { NodeResizer, useReactFlow, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useIsOverview } from "@/OverviewContext";
import { tokenColor, tokenPx } from "@/live/overlay/slotStyle";
import { subscribeVizRescale } from "@/lib/viz/vizRescale";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { LengthField } from "@/lib/length/LengthField";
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
  clamp,
  isBlackKey,
  isC,
  foldedPitches,
  PianoRollPlayhead,
  PianoRollArmButton,
  usePianoRollInArrangement,
} from "@/nodes/pianoRollShared";
import type { MidiNoteDescriptor, PortDescriptor } from "@/types";

const CELL_PX = 12;
const PX_PER_BEAT = CELL_PX / STEP_LENGTH_BEATS;
// Mirrors the pitch-label column's own `w-8` Tailwind width (2rem @ the
// default 16px root) — same "pixel constant mirrors a Tailwind class used
// below" precedent CELL_PX already sets for `h-3 w-3`. Needed so the
// playhead overlay (absolutely positioned against the whole grid, not one
// row) lines up with the step columns instead of the label gutter.
const LABEL_WIDTH_PX = 32;
// Quiet time after the last scroll tick before the offset is saved.
const SCROLL_SAVE_DEBOUNCE_MS = 250;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function PianoRollNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];
  const patternLengthBeats = data.patternLengthBeats ?? 8;
  const numSteps = Math.max(1, Math.round(patternLengthBeats * STEPS_PER_BEAT));
  // In the arrangement the pattern length is unused: the card keeps its
  // compact grid, the lane and the docked editor show the whole song.
  const inArrangement = usePianoRollInArrangement(nodeId);

  const setPianoRollNotes = useGraphStore((s) => s.setPianoRollNotes);
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  // A length-drag measures cursor travel in raw client pixels, but the note
  // is drawn in canvas-local units that React Flow scales by the live zoom.
  // Without dividing that pixel delta back down by the zoom, the note end
  // races ahead of (zoomed in) or lags behind (zoomed out) the cursor.
  const { getZoom } = useReactFlow();

  // Live preview for a note currently being created by dragging from an
  // empty grid cell.
  const [createPreview, setCreatePreview] = useState<MidiNoteDescriptor | null>(null);
  // Lets an unmount mid-drag tear down the still-live window listeners
  // instead of leaking them — same precedent as PianoRollEditor.tsx.
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  const isOverview = useIsOverview();
  const setPianoRollSize = useGraphStore((s) => s.setPianoRollSize);
  const setPianoRollScroll = useGraphStore((s) => s.setPianoRollScroll);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);
  const resizeStartPosition = useRef<{ x: number; y: number } | null>(null);

  const gridScrollRef = useRef<HTMLDivElement>(null);
  // The offset waiting for its debounced save. Non-null means the user is
  // scrolling right now, so a saved value must not be applied over them. A
  // ref rather than reading the element, which is gone by unmount cleanup.
  const pendingScrollRef = useRef<{ x: number; y: number } | null>(null);
  const scrollSaveTimerRef = useRef<number | null>(null);
  const savedScrollX = data.pianoRollScrollX ?? 0;
  const savedScrollY = data.pianoRollScrollY ?? 0;

  // Runs on mount and when the saved offset moves, which covers a project
  // load that reuses this node id without remounting and a second instance
  // of this node in the Overview. Layout effect, so no frame paints unscrolled.
  useLayoutEffect(() => {
    const el = gridScrollRef.current;
    if (!el || pendingScrollRef.current) return;
    el.scrollLeft = savedScrollX;
    el.scrollTop = savedScrollY;
  }, [savedScrollX, savedScrollY]);

  const flushScrollSave = useCallback(() => {
    if (scrollSaveTimerRef.current !== null) window.clearTimeout(scrollSaveTimerRef.current);
    scrollSaveTimerRef.current = null;
    const pending = pendingScrollRef.current;
    pendingScrollRef.current = null;
    if (pending) void setPianoRollScroll(nodeId, pending.x, pending.y);
  }, [nodeId, setPianoRollScroll]);

  // Entering a group unmounts this node, so a pending save goes out now.
  useEffect(() => flushScrollSave, [flushScrollSave]);

  function handleGridScroll(e: React.UIEvent<HTMLDivElement>) {
    pendingScrollRef.current = { x: e.currentTarget.scrollLeft, y: e.currentTarget.scrollTop };
    repaint();
    if (scrollSaveTimerRef.current !== null) window.clearTimeout(scrollSaveTimerRef.current);
    scrollSaveTimerRef.current = window.setTimeout(flushScrollSave, SCROLL_SAVE_DEBOUNCE_MS);
  }

  // Fold hides every row with no note in it. Local view state only.
  const [folded, setFolded] = useState(false);
  // Piano Roll v2 (D7 A): unfolded, the range fits the notes with an
  // octave of room either side, so a sketch never scrolls through empty
  // octaves. The docked editor shows all 128 pitches.
  const pitches = useMemo(() => (folded ? foldedPitches(notes) : fittedPitches(notes)), [folded, notes]);
  function changePatternLength(beats: number) {
    if (!Number.isFinite(beats) || beats <= 0) return;
    void setPianoRollNotes(nodeId, notes, beats);
  }

  // Starts a new note at (pitch, step) and lets the user drag right to set
  // its length before it's committed — a plain click (no real movement)
  // still adds a note at the default one-step length, same as before.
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

  // ---- the grid: one canvas over the visible window ----------------------
  // Piano Roll v2 (D7 A). The canvas covers only what the scroll box shows
  // and moves with it, so a long pattern costs a node-sized bitmap, not a
  // button per cell.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const paintState = useRef({ notes, pitches, numSteps, createPreview });
  paintState.current = { notes, pitches, numSteps, createPreview };
  const repaint = useCallback(() => {
    const canvas = canvasRef.current;
    const scroller = gridScrollRef.current;
    if (canvas && scroller) paintNodeGrid(canvas, scroller, paintState.current);
  }, []);
  useLayoutEffect(repaint, [repaint, notes, pitches, numSteps, createPreview]);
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

  // Grid coordinates of a pointer: the canvas zoom is divided out.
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

  function onGridPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    const p = gridPoint(e);
    if (!p || p.inLabels || p.step < 0 || p.step >= numSteps) return;
    const pitch = pitches[p.row];
    const hit = noteAt(pitch, p.beat);
    if (hit) {
      // A plain click on a note does nothing; Shift+click removes it.
      e.stopPropagation();
      if (e.shiftKey) removeNote(hit);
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
    const title = hit
      ? `${pitchName(hit.pitch)} @ beat ${hit.startBeat.toFixed(2)}, ${hit.lengthBeats.toFixed(2)} beats long, velocity ${normalizedToMidiVelocity(hit.velocity)}. Shift+click to remove.`
      : `${pitchName(pitch)} @ beat ${(Math.max(0, p.step) * STEP_LENGTH_BEATS).toFixed(2)}: click to add a note, drag to set its length`;
    if (canvas.title !== title) canvas.title = title;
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
        // The Overview ignores a resize's own changes (OverviewCanvas.tsx's
        // onNodesChange), and its position there is not the canvas position.
        isVisible={selected && !isOverview}
        handleClassName="node-resize-handle piano-roll-node__resize-handle"
        lineClassName="node-resize-line piano-roll-node__resize-line"
        onResizeStart={(_event, params) => {
          resizeStartPosition.current = { x: params.x, y: params.y };
        }}
        onResizeEnd={(_event, params) => {
          void setPianoRollSize(nodeId, params.width, params.height);

          // A top or left handle also moves the node, same as MeterNode.tsx.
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
          {inArrangement ? (
            <ArrangementBadge nodeId={nodeId} />
          ) : (
            <LengthField
              beats={patternLengthBeats}
              onChange={changePatternLength}
              min={STEP_LENGTH_BEATS}
              className="piano-roll-node__length-field"
            />
          )}
          <button
            type="button"
            onClick={() => setFolded((f) => !f)}
            aria-pressed={folded}
            className={chipButtonClass(folded ? "selected" : "neutral", "piano-roll-node__fold-button")}
            title={folded ? "Show every pitch row" : "Fold: hide rows with no notes"}
          >
            Fold
          </button>
          <PianoRollArmButton nodeId={nodeId} label={false} />
          <button
            type="button"
            onClick={() => openNodeEditor(nodeId, "pianoroll")}
            className={chipButtonClass("neutral", "piano-roll-node__edit-button")}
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
      </div>
    </>
  );
}

export const PianoRollNode = memo(PianoRollNodeImpl);

// Unfolded rows: whole octaves around the notes plus one either side, C2 to
// B4 when there are none. Top row first.
function fittedPitches(notes: MidiNoteDescriptor[]): number[] {
  let lo = 48;
  let hi = 83;
  if (notes.length > 0) {
    const min = Math.min(...notes.map((n) => n.pitch));
    const max = Math.max(...notes.map((n) => n.pitch));
    lo = Math.max(0, Math.floor(min / 12) * 12 - 12);
    hi = Math.min(127, Math.floor(max / 12) * 12 + 23);
  }
  const out: number[] = [];
  for (let p = hi; p >= lo; p--) out.push(p);
  return out;
}

// The editor's colours: amber notes, sky C lines, key-shaded rows.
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

  // Labels scroll with the rows, as the DOM labels did.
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