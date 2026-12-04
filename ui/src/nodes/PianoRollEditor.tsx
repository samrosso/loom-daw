/**
 * PianoRollEditor: the Piano Roll's docked editor (EditorPanel.tsx).
 *
 * Piano Roll v2. The grid, the keys, the ruler and the notes are one canvas
 * (D2), redrawn on a data, view or scroll change and never per note. A
 * transparent scroller lies on top of it: it owns the native scrollbars and
 * every pointer event, and the canvas draws the window the scroller shows.
 * Hit testing is plain math over the note list, so hover hints and cursors
 * come from the same code that drags.
 *
 * Notes are identified by `id` (lib/noteIds.ts), so a selection survives
 * an edit, an undo and a reload. Every edit is one setPianoRollNotes call
 * and one undo step, built by pianoRollEditorModel.ts. A drag in progress
 * lives in `ia` (a ref) and redraws the canvas without a React render.
 *
 * Gestures, following the app-wide modifier rule (Ctrl adds, Shift
 * removes, Alt frees):
 * - Click empty grid: add a note, drag to set its length. With a
 *   selection, the click clears it instead.
 * - Click a note: select it. Ctrl+click toggles. Ctrl+drag empty grid: box.
 * - Drag a note body or edge: move or resize the whole selection.
 * - Shift+click or Shift+drag: remove the notes passed over.
 * - Alt while dragging or adding: off the grid.
 * - Ctrl+wheel zooms time, Alt+wheel zooms rows, around the pointer.
 * - Keys: Delete, Esc, Ctrl+A/C/X/V/D, arrows nudge, Q quantizes.
 *
 * View state (grid, fold, zoom, scroll) is saved on the node through
 * NodeDescriptor.editorView, like the Custom Curve editor's.
 *
 * In the arrangement (the node has a Piano Roll lane) the grid spans the
 * song instead of the pattern and the playhead does not wrap.
 */
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import * as bridge from "@/bridge";
import {
  DEFAULT_VELOCITY_MIDI,
  MIN_NOTE_LENGTH_BEATS,
  pitchName,
  midiToNormalizedVelocity,
  normalizedToMidiVelocity,
  clamp,
  isBlackKey,
  isC,
  usePianoRollInArrangement,
  usePianoRollTimelineBeats,
  PianoRollArmButton,
} from "@/nodes/pianoRollShared";
import {
  FULL_PITCHES,
  GRID_OPTIONS,
  MAX_PX_PER_BEAT,
  MAX_ROW_PX,
  MIN_PX_PER_BEAT,
  MIN_ROW_PX,
  copyNotes,
  dragNotes,
  dropOverlaps,
  duplicateNotes,
  foldPitches,
  inScale,
  scaleMask,
  snapToScale,
  chordPitches,
  transposeByDegrees,
  humanizeNotes,
  legatoNotes,
  reverseNotes,
  invertNotes,
  rampVelocity,
  CHORD_SHAPES,
  CHORD_LABELS,
  noteEnd,
  parseEditorView,
  pasteNotes,
  quantizeNotes,
  readClipboard,
  setOnSelection,
  shiftNotes,
  snapTo,
  summarize,
  transposeNotes,
  type DragMode,
  type FoldMode,
  type PianoRollEditorView,
  type SelectionSummary,
} from "@/nodes/pianoRollEditorModel";
import { nextNoteId, withNoteIds } from "@/lib/noteIds";
import type { MidiNoteDescriptor } from "@/types";
import { ArrangementBadge } from "@/arrangement/ArrangementBadge";
import { DockHeader, DockSeparator } from "@/dock/dockSlots";
import {
  DOCK_COMPACT_PX,
  DOCK_NARROW_PX,
  DockChoiceList,
  DockField,
  DockMenu,
  DockMenuItem,
  DockPopRow,
  DockPopSection,
  DockRootGrid,
  DockScope,
  DockSegmented,
  useDockMenuClose,
  useElementWidth,
} from "@/dock/DockControls";
import { chipButtonClass } from "@/lib/buttonStyles";
import { beatOfBar } from "@/arrangement/arrangementMath";
import { findDroppedMidiFile, isExternalFileDrag, stageDroppedMidiFile } from "@/lib/externalMidiDrop";
import { tokenColor, tokenPx } from "@/live/overlay/slotStyle";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { SIXTEENTHS_PER_BAR, SIXTEENTHS_PER_BEAT, SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import { SCALE_INTERVALS, SCALE_LABELS } from "@/nodes/scaleFitShared";
import {
  COMMON_CCS,
  DEFAULT_LANE_H,
  MAX_LANE_H,
  MIN_LANE_H,
  curveValueAt,
  laneColor,
  laneKey,
  nextLaneId,
  paintPoints,
  resolveLanes,
  sortPoints,
  type LaneView,
  type ShownLane,
} from "@/nodes/pianoRollLanes";
import { MAX_PIANO_ROLL_LANES, type PianoRollLane, type PianoRollLanePoint } from "@/types";

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

const KEYS_W = 52; // the keyboard column
const RULER_H = 20;
const SCALE_BAR_W = 4; // the in-key bar on the keyboard's right edge
const LANE_PAD = 4; // a lane's value range sits this far inside its top and bottom
const EDGE_PX = 5; // how close to a note's end grabs a resize
const CLICK_SLOP_PX = 3;
const LENGTH_GRAB_PX = 6; // how close to the ruler's pattern end grabs the length handle
const VIEW_SAVE_DELAY_MS = 400;
const EMPTY_NOTES: MidiNoteDescriptor[] = [];
const EMPTY_LANES: PianoRollLane[] = [];

// Step input from the computer keyboard, by physical key so every layout
// gets the same piano shape: the home row is the white keys from C, the
// row above the black keys. Z and X move the octave.
const STEP_KEY_OFFSETS: Record<string, number> = {
  KeyA: 0,
  KeyW: 1,
  KeyS: 2,
  KeyE: 3,
  KeyD: 4,
  KeyF: 5,
  KeyT: 6,
  KeyG: 7,
  KeyY: 8,
  KeyH: 9,
  KeyU: 10,
  KeyJ: 11,
  KeyK: 12,
  KeyO: 13,
  KeyL: 14,
};

const LANE_HINTS: Record<ShownLane["kind"], string> = {
  velocity: "Velocity   [Drag] a stem: set it, the whole selection when selected   [Drag] empty space: a ramp",
  chance: "How often each note plays   [Drag] a stem: set it   [Drag] empty space: a ramp",
  cc: "A MIDI CC sent on the MIDI out, looping with the pattern   [Click]: add a point   [Drag]: paint   [Shift]+[Click]: remove",
  bend: "Pitch bend sent on the MIDI out, middle is none   [Click]: add a point   [Drag]: paint   [Shift]+[Click]: remove",
  mod: "A modulation curve on this lane's purple Control out   [Click]: add a point   [Drag]: paint   [Shift]+[Click]: remove",
};

type Hit =
  | { region: "ruler"; beat: number }
  | { region: "keys"; pitch: number | undefined }
  | { region: "grid"; pitch: number | undefined; row: number; beat: number; note: MidiNoteDescriptor | null; zone: DragMode };

// A gesture in progress. Drawn from here, committed on release.
type Interaction =
  | { kind: "drag"; preview: MidiNoteDescriptor[] }
  | { kind: "create"; notes: MidiNoteDescriptor[] }
  | { kind: "box"; x0: number; y0: number; x1: number; y1: number; ids: Set<number> }
  | { kind: "sweep"; ids: Set<number> }
  | {
      kind: "velocity";
      preview: MidiNoteDescriptor[];
      // A ramp drag's guide, in beats and values, on the lane key.
      line?: { key: string; b0: number; v0: number; b1: number; v1: number };
    }
  | { kind: "lane"; key: string; points: PianoRollLanePoint[] }
  | { kind: "length"; beats: number };

// ---- bar.beat.16 text, 4/4 like LengthField ------------------------------

function formatPosition16(beats: number): string {
  const ticks = Math.max(0, Math.round(beats / SIXTEENTH_BEATS));
  const bar = Math.floor(ticks / SIXTEENTHS_PER_BAR);
  const rem = ticks - bar * SIXTEENTHS_PER_BAR;
  const beat = Math.floor(rem / SIXTEENTHS_PER_BEAT);
  return `${bar + 1}.${beat + 1}.${rem - beat * SIXTEENTHS_PER_BEAT + 1}`;
}

function formatLength16(beats: number): string {
  const ticks = beats / SIXTEENTH_BEATS;
  const whole = Math.round(ticks);
  if (Math.abs(ticks - whole) > 1e-6) return `${beats.toFixed(3)} b`;
  const bars = Math.floor(whole / SIXTEENTHS_PER_BAR);
  const rem = whole - bars * SIXTEENTHS_PER_BAR;
  const beat = Math.floor(rem / SIXTEENTHS_PER_BEAT);
  return `${bars}.${beat}.${rem - beat * SIXTEENTHS_PER_BEAT}`;
}

// "bar.beat.16" (1-based for a position, counts for a length), or a plain
// number of beats. Null when unreadable.
function parse16(text: string, position: boolean): number | null {
  const t = text.trim();
  if (t === "") return null;
  // Three whole parts read as bar.beat.16; anything else, "1.5" too, as beats.
  const parts = t.split(".");
  if (parts.length === 3 && parts.every((p) => /^\d+$/.test(p))) {
    const [a, b, c] = parts.map(Number);
    const base = position ? 1 : 0;
    return ((a - base) * SIXTEENTHS_PER_BAR + (b - base) * SIXTEENTHS_PER_BEAT + (c - base)) * SIXTEENTH_BEATS;
  }
  const n = Number(t.replace(/\s*b$/, ""));
  return Number.isFinite(n) ? n : null;
}

// ---- the panel -----------------------------------------------------------

export function PianoRollEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const commitNotes = useGraphStore((s) => s.setPianoRollNotes);
  const setEditorView = useGraphStore((s) => s.setEditorView);
  const importPianoRollMidi = useGraphStore((s) => s.importPianoRollMidi);
  const exportPianoRollMidi = useGraphStore((s) => s.exportPianoRollMidi);
  // Selection paints in the accent: a theme change renders, and any render repaints.
  useGraphStore((s) => s.accentHue);
  const arrangement = useGraphStore((s) => s.arrangement);

  const rawNotes = node?.data.notes ?? EMPTY_NOTES;
  const notes = useMemo(() => withNoteIds(rawNotes), [rawNotes]);
  const patternLengthBeats = node?.data.patternLengthBeats ?? 8;
  const inArrangement = usePianoRollInArrangement(nodeId);
  const timelineBeats = usePianoRollTimelineBeats(nodeId, notes, patternLengthBeats);

  // The view is local while the editor is open and saved on the node after
  // a short pause, so a wheel zoom does not send a bridge call per notch.
  const savedViewRaw = node?.data.editorView;
  const [view, setView] = useState<PianoRollEditorView>(() => parseEditorView(savedViewRaw));
  const stepBeats = 1 / view.stepsPerBeat;

  const [size, setSize] = useState({ w: 0, h: 0 });
  const fitPxPerBeat = clamp((size.w - KEYS_W - 16) / Math.max(1, timelineBeats), MIN_PX_PER_BEAT, 160);
  const pxPerBeat = view.pxPerBeat ?? (size.w > 0 ? fitPxPerBeat : 80);
  const rowPx = view.rowPx;

  const mask = useMemo(() => scaleMask(view), [view]);
  const pitches = useMemo(
    () => (view.fold === "notes" ? foldPitches(notes) : view.fold === "key" && mask !== null ? FULL_PITCHES.filter((p) => inScale(mask, p)) : FULL_PITCHES),
    [view.fold, mask, notes]
  );
  const rowOf = useMemo(() => {
    const m = new Map<number, number>();
    pitches.forEach((p, i) => m.set(p, i));
    return m;
  }, [pitches]);

  const barStarts = useMemo(() => {
    const starts: number[] = [];
    for (let bar = 0; bar < 8192; bar++) {
      const beat = beatOfBar(arrangement, bar);
      if (beat >= timelineBeats - 1e-6) break;
      starts.push(beat);
    }
    return starts;
  }, [arrangement, timelineBeats]);

  const [selectionRaw, setSelection] = useState<Set<number>>(() => new Set());
  // Ids an undo or another edit removed drop out here.
  const selection = useMemo(() => {
    const live = new Set<number>();
    for (const n of notes) if (selectionRaw.has(n.id ?? 0)) live.add(n.id ?? 0);
    return live.size === selectionRaw.size ? selectionRaw : live;
  }, [notes, selectionRaw]);
  const summary = useMemo(() => summarize(notes, selection), [notes, selection]);

  // Phase 5: another Piano Roll's notes as outlines, and the choices.
  const allNodes = useGraphStore((s) => s.nodes);
  const ghostChoices = useMemo(
    () => allNodes.filter((n) => n.data.kind === "pianoroll" && Number(n.id) !== nodeId).map((n) => ({ value: Number(n.id), label: n.data.name || "Piano Roll" })),
    [allNodes, nodeId]
  );
  const ghostNotes = useMemo(
    () => allNodes.find((n) => Number(n.id) === view.ghostNodeId && n.data.kind === "pianoroll")?.data.notes ?? EMPTY_NOTES,
    [allNodes, view.ghostNodeId]
  );

  const laneData = node?.data.pianoRollLanes ?? EMPTY_LANES;
  const shownLanes = useMemo(() => resolveLanes(view.lanes, laneData), [view.lanes, laneData]);
  const setLaneData = useGraphStore((s) => s.setPianoRollLanes);

  // Where Ctrl+V lands: the last clicked beat on the grid or the ruler.
  const [cursorBeat, setCursorBeat] = useState(0);
  const lastLengthRef = useRef<number | null>(null);

  const rootRef = useRef<HTMLDivElement>(null);
  const stageRef = useRef<HTMLDivElement>(null);
  const scrollerRef = useRef<HTMLDivElement>(null);
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const laneCanvases = useRef(new Map<string, HTMLCanvasElement>());
  const lanesBoxRef = useRef<HTMLDivElement>(null);
  const playheadRef = useRef<HTMLDivElement>(null);
  const lanePlayheadRef = useRef<HTMLDivElement>(null);
  const ia = useRef<Interaction | null>(null);
  const hoverRef = useRef<{ noteId: number | null; pitch: number | null; region: string } | null>(null);
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);
  const lastPointer = useRef<{ clientX: number; clientY: number } | null>(null);

  // Everything a handler or the painter reads, current as of the last render.
  const L = useRef({
    notes,
    selection,
    pitches,
    rowOf,
    pxPerBeat,
    rowPx,
    stepBeats,
    timelineBeats,
    patternLengthBeats,
    cursorBeat,
    barStarts,
    inArrangement,
    view,
    laneData,
    shownLanes,
    ghostNotes,
  });
  L.current = {
    notes,
    selection,
    pitches,
    rowOf,
    pxPerBeat,
    rowPx,
    stepBeats,
    timelineBeats,
    patternLengthBeats,
    cursorBeat,
    barStarts,
    inArrangement,
    view,
    laneData,
    shownLanes,
    ghostNotes,
  };

  const commit = useCallback(
    (next: MidiNoteDescriptor[]) => void commitNotes(nodeId, next, L.current.patternLengthBeats),
    [commitNotes, nodeId]
  );

  // The store's notes right now. setPianoRollNotes patches the store before
  // its bridge call, so this sees an edit made a moment ago, even before
  // React has rendered it. Step input places notes faster than renders.
  const freshNotes = useCallback(
    () => withNoteIds(useGraphStore.getState().nodes.find((n) => Number(n.id) === nodeId)?.data.notes ?? EMPTY_NOTES),
    [nodeId]
  );

  // ---- audition: one note at a time through the node's MIDI out ----------

  const auditionPitch = useRef<number | null>(null);
  const audition = useCallback(
    (pitch: number | null, velocity = DEFAULT_VELOCITY_MIDI / 127) => {
      const prev = auditionPitch.current;
      if (prev === pitch) return;
      if (prev !== null) void bridge.previewPianoRollNote(nodeId, prev, 0, false);
      if (pitch !== null) void bridge.previewPianoRollNote(nodeId, pitch, velocity, true);
      auditionPitch.current = pitch;
    },
    [nodeId]
  );
  useEffect(
    () => () => {
      auditionPitch.current = null;
      void bridge.releasePianoRollPreviews(nodeId);
    },
    [nodeId]
  );

  // ---- view persistence ----------------------------------------------------

  const saveTimer = useRef<number | null>(null);
  const pendingSave = useRef<string | null>(null);
  const flushView = useCallback(() => {
    if (saveTimer.current !== null) window.clearTimeout(saveTimer.current);
    saveTimer.current = null;
    if (pendingSave.current !== null) void setEditorView(nodeId, pendingSave.current);
    pendingSave.current = null;
  }, [nodeId, setEditorView]);
  const scheduleViewSave = useCallback(() => {
    const sc = scrollerRef.current;
    const v = L.current.view;
    // Undefined fields (an unset zoom) drop out of the JSON.
    pendingSave.current = JSON.stringify({ ...v, ...(sc ? { scrollX: sc.scrollLeft, scrollY: sc.scrollTop } : {}) });
    if (saveTimer.current !== null) window.clearTimeout(saveTimer.current);
    saveTimer.current = window.setTimeout(flushView, VIEW_SAVE_DELAY_MS);
  }, [flushView]);
  useEffect(() => flushView, [flushView]);
  const viewMounted = useRef(false);
  useEffect(() => {
    if (!viewMounted.current) {
      viewMounted.current = true;
      return;
    }
    scheduleViewSave();
  }, [view, scheduleViewSave]);

  // ---- size, first scroll, zoom anchoring --------------------------------

  useLayoutEffect(() => {
    const stage = stageRef.current;
    if (!stage) return;
    const ro = new ResizeObserver(() => setSize({ w: stage.clientWidth, h: stage.clientHeight }));
    ro.observe(stage);
    setSize({ w: stage.clientWidth, h: stage.clientHeight });
    return () => ro.disconnect();
  }, []);

  // A zoom keeps the beat or row under the pointer still: the scroll it
  // needs is applied once the spacer has its new size.
  const pendingScroll = useRef<{ left?: number; top?: number } | null>(null);
  const framed = useRef(false);
  useLayoutEffect(() => {
    const sc = scrollerRef.current;
    if (!sc || size.h === 0) return;
    if (!framed.current) {
      framed.current = true;
      const saved = L.current.view;
      if (saved.scrollX !== undefined || saved.scrollY !== undefined) {
        sc.scrollLeft = saved.scrollX ?? 0;
        sc.scrollTop = saved.scrollY ?? 0;
      } else {
        // Opens on the notes, or on C3 when there are none.
        const ps = notes.map((n) => n.pitch);
        const mid = ps.length ? (Math.min(...ps) + Math.max(...ps)) / 2 : 60;
        const row = rowOf.get(Math.round(mid)) ?? pitches.findIndex((p) => p <= mid);
        sc.scrollTop = Math.max(0, row * rowPx + rowPx / 2 - (size.h - RULER_H) / 2);
      }
    }
    const p = pendingScroll.current;
    if (p) {
      if (p.left !== undefined) sc.scrollLeft = p.left;
      if (p.top !== undefined) sc.scrollTop = p.top;
      pendingScroll.current = null;
    }
  });

  // ---- painting ----------------------------------------------------------

  const rafRef = useRef(0);
  const placePlayhead = useCallback(() => {
    const sc = scrollerRef.current;
    const lines = [playheadRef.current, lanePlayheadRef.current];
    if (!sc) return;
    const { pxPerBeat: ppb, timelineBeats: tl, inArrangement: arr } = L.current;
    const ppq = liveStore.get("transport", "ppqPosition") ?? 0;
    const beat = arr ? ppq : ((ppq % tl) + tl) % tl;
    const x = KEYS_W + beat * ppb - sc.scrollLeft;
    const visible = beat >= 0 && beat <= tl && x >= KEYS_W && x <= sc.clientWidth;
    for (const el of lines) {
      if (!el) continue;
      el.style.visibility = visible ? "visible" : "hidden";
      el.style.transform = `translateX(${x}px)`;
    }
  }, []);

  const paint = useCallback(() => {
    rafRef.current = 0;
    const sc = scrollerRef.current;
    const canvas = canvasRef.current;
    if (!sc || !canvas) return;
    paintGrid(canvas, sc, L.current, ia.current, hoverRef.current);
    for (const lane of L.current.shownLanes) {
      const lc = laneCanvases.current.get(lane.key);
      if (!lc) continue;
      if (lane.kind === "velocity" || lane.kind === "chance") paintNoteLane(lc, sc, L.current, ia.current, lane);
      else paintCurveLane(lc, sc, L.current, ia.current, lane);
    }
    placePlayhead();
  }, [placePlayhead]);

  const requestDraw = useCallback(() => {
    if (rafRef.current === 0) rafRef.current = requestAnimationFrame(paint);
  }, [paint]);
  useEffect(() => () => cancelAnimationFrame(rafRef.current), []);

  // Any render (data, view, selection, size) repaints.
  useLayoutEffect(() => {
    requestDraw();
  });

  useLiveFrame([{ channel: "transport", key: "ppqPosition" }], placePlayhead);

  // ---- hit testing -------------------------------------------------------

  const hitTest = useCallback((clientX: number, clientY: number): Hit | null => {
    const sc = scrollerRef.current;
    if (!sc) return null;
    const rect = sc.getBoundingClientRect();
    const x = clientX - rect.left;
    const y = clientY - rect.top;
    const { pxPerBeat: ppb, rowPx: rp, pitches: ps, rowOf: ro, notes: ns, selection: sel } = L.current;
    const beat = (x - KEYS_W + sc.scrollLeft) / ppb;
    if (y < RULER_H) return { region: "ruler", beat: Math.max(0, beat) };
    const row = Math.floor((y - RULER_H + sc.scrollTop) / rp);
    const pitch = ps[row];
    if (x < KEYS_W) return { region: "keys", pitch };
    const cx = x - KEYS_W + sc.scrollLeft;
    let found: MidiNoteDescriptor | null = null;
    let zone: DragMode = "move";
    // Last drawn wins, and selected notes are drawn last.
    for (let pass = 0; pass < 2 && !found; pass++) {
      for (let i = ns.length - 1; i >= 0; i--) {
        const n = ns[i];
        if (sel.has(n.id ?? 0) !== (pass === 0)) continue;
        if (ro.get(n.pitch) !== row) continue;
        const x0 = n.startBeat * ppb;
        const x1 = noteEnd(n) * ppb;
        if (cx < x0 || cx > Math.max(x1, x0 + 3)) continue;
        found = n;
        const grab = Math.min(EDGE_PX, (x1 - x0) / 3);
        zone = cx - x0 <= grab ? "resize-start" : x1 - cx <= grab ? "resize-end" : "move";
        break;
      }
    }
    return { region: "grid", pitch, row, beat: Math.max(0, beat), note: found, zone };
  }, []);

  // ---- hover: cursor and the dock's hint line ----------------------------

  const updateHover = useCallback(
    (e: { clientX: number; clientY: number; ctrlKey: boolean; shiftKey: boolean; metaKey: boolean }) => {
      const sc = scrollerRef.current;
      if (!sc || ia.current) return;
      const hit = hitTest(e.clientX, e.clientY);
      let cursor = "default";
      let hint = "";
      const next = { noteId: null as number | null, pitch: null as number | null, region: hit?.region ?? "" };
      if (hit?.region === "ruler") {
        const s = L.current;
        if (!s.inArrangement && Math.abs(hit.beat - s.timelineBeats) * s.pxPerBeat <= LENGTH_GRAB_PX) {
          cursor = "ew-resize";
          hint = "Pattern end   [Drag]: set the pattern length, on the grid   [Alt]: off the grid";
        } else {
          cursor = "pointer";
          hint = "Ruler   [Click]: put the paste cursor here   [Drag] the pattern end: set the length";
        }
      } else if (hit?.region === "keys") {
        next.pitch = hit.pitch ?? null;
        cursor = "pointer";
        hint = hit.pitch === undefined ? "" : `${pitchName(hit.pitch)}   [Click] or [Drag] along the keys: hear them through the node`;
      } else if (hit?.region === "grid") {
        next.pitch = hit.pitch ?? null;
        if (hit.note) {
          const n = hit.note;
          next.noteId = n.id ?? null;
          cursor = e.shiftKey ? "not-allowed" : hit.zone === "move" ? "grab" : "ew-resize";
          hint = `${pitchName(n.pitch)}, velocity ${normalizedToMidiVelocity(n.velocity)}   [Drag]: move the selection   [Drag] an edge: resize   [Ctrl]+[Click]: add or drop   [Shift]+[Click]: remove   [Alt]: off the grid`;
        } else {
          cursor = e.shiftKey ? "not-allowed" : e.ctrlKey || e.metaKey ? "crosshair" : "cell";
          hint =
            L.current.selection.size > 0
              ? "[Click]: clear the selection   [Ctrl]+[Drag]: box select   [Shift]+[Drag]: sweep remove   [Ctrl]+[Wheel] [Alt]+[Wheel]: zoom"
              : "[Click]: add a note   [Drag]: set its length   [Ctrl]+[Drag]: box select   [Shift]+[Drag]: sweep remove   [Alt]: off the grid   [Ctrl]+[Wheel] [Alt]+[Wheel]: zoom";
        }
      }
      sc.style.cursor = cursor;
      const prev = hoverRef.current;
      hoverRef.current = next;
      if (!prev || prev.noteId !== next.noteId || prev.pitch !== next.pitch || prev.region !== next.region) requestDraw();
      if (sc.dataset.hint !== hint) {
        if (hint) sc.dataset.hint = hint;
        else delete sc.dataset.hint;
        // The hint bar reads data-hint on pointerover, which a canvas only
        // fires once. Re-announce it whenever the hovered thing changes.
        sc.dispatchEvent(new PointerEvent("pointerover", { bubbles: true }));
      }
    },
    [hitTest, requestDraw]
  );

  const onPointerLeave = useCallback(() => {
    if (hoverRef.current) {
      hoverRef.current = null;
      requestDraw();
    }
  }, [requestDraw]);

  // ---- gestures ------------------------------------------------------------

  const track = useCallback((onMove: (ev: PointerEvent) => void, onUp: (ev: PointerEvent) => void) => {
    function move(ev: PointerEvent) {
      onMove(ev);
    }
    function up(ev: PointerEvent) {
      cleanup();
      onUp(ev);
    }
    function cleanup() {
      window.removeEventListener("pointermove", move);
      window.removeEventListener("pointerup", up);
      window.removeEventListener("pointercancel", up);
      dragCleanupRef.current = null;
    }
    dragCleanupRef.current?.();
    window.addEventListener("pointermove", move);
    window.addEventListener("pointerup", up);
    window.addEventListener("pointercancel", up);
    dragCleanupRef.current = cleanup;
  }, []);

  const beatAtClientX = useCallback((clientX: number) => {
    const sc = scrollerRef.current;
    if (!sc) return 0;
    return (clientX - sc.getBoundingClientRect().left - KEYS_W + sc.scrollLeft) / L.current.pxPerBeat;
  }, []);

  const beginNoteDrag = useCallback(
    (e: React.PointerEvent, note: MidiNoteDescriptor, mode: DragMode) => {
      const s = L.current;
      const id = note.id ?? 0;
      const wasSelected = s.selection.has(id);
      const ids = wasSelected ? new Set(s.selection) : new Set([id]);
      if (!wasSelected) setSelection(ids);
      const startX = e.clientX;
      const startY = e.clientY;
      let moved = false;
      let preview = s.notes;
      const hear = s.view.audition && mode === "move";
      if (hear) audition(note.pitch, note.velocity);

      track(
        (ev) => {
          if (!moved && Math.abs(ev.clientX - startX) <= CLICK_SLOP_PX && Math.abs(ev.clientY - startY) <= CLICK_SLOP_PX) return;
          moved = true;
          const dx = (ev.clientX - startX) / s.pxPerBeat;
          const free = ev.altKey;
          // The grabbed note's moving edge lands on the grid; the rest of
          // the selection keeps its offsets from it.
          const ref = mode === "resize-end" ? noteEnd(note) : note.startBeat;
          const target = free ? ref + dx : snapTo(ref + dx, s.stepBeats);
          let rows = mode === "move" ? Math.round((ev.clientY - startY) / s.rowPx) : 0;
          // In key: the grabbed note lands on a scale row, the rest follow.
          const keyMask = scaleMask(s.view);
          if (rows !== 0 && !free && keyMask !== null && s.view.fold === "off") {
            const from = s.rowOf.get(note.pitch) ?? 0;
            const want = s.pitches[clamp(from + rows, 0, s.pitches.length - 1)];
            const snapped = snapToScale(keyMask, want, rows > 0 ? -1 : 1);
            rows = (s.rowOf.get(snapped) ?? from + rows) - from;
          }
          preview = dragNotes(s.notes, ids, mode, { beats: target - ref, rows }, s.pitches, s.rowOf, s.timelineBeats);
          if (hear) {
            const grabbed = preview.find((n) => n.id === id);
            if (grabbed) audition(grabbed.pitch, grabbed.velocity);
          }
          ia.current = { kind: "drag", preview };
          requestDraw();
        },
        () => {
          ia.current = null;
          if (hear) audition(null);
          if (!moved) {
            // A plain click inside a selection narrows it to this note.
            if (wasSelected && s.selection.size > 1) setSelection(new Set([id]));
            requestDraw();
            return;
          }
          if (mode !== "move") {
            const after = preview.find((n) => n.id === id);
            if (after) lastLengthRef.current = after.lengthBeats;
          }
          commit(dropOverlaps(preview, ids));
        }
      );
    },
    [audition, commit, requestDraw, track]
  );

  const beginCreate = useCallback(
    (e: React.PointerEvent, pitch: number, beat: number) => {
      const s = L.current;
      const step = s.stepBeats;
      const start = clamp(e.altKey ? beat : Math.floor(beat / step + 1e-9) * step, 0, Math.max(0, s.timelineBeats - MIN_NOTE_LENGTH_BEATS));
      const maxLength = Math.max(MIN_NOTE_LENGTH_BEATS, s.timelineBeats - start);
      const defaultLength = clamp(lastLengthRef.current ?? step, MIN_NOTE_LENGTH_BEATS, maxLength);
      // The chord brush places a whole shape, built on the node's scale.
      const shape = e.altKey ? "off" : s.view.chord;
      const chord = chordPitches(shape, scaleMask(s.view), pitch);
      let nextId = nextNoteId(s.notes);
      const velocity = midiToNormalizedVelocity(DEFAULT_VELOCITY_MIDI);
      let made: MidiNoteDescriptor[] = chord.map((p) => ({ id: nextId++, pitch: p, startBeat: start, lengthBeats: defaultLength, velocity }));
      const ids = new Set(made.map((n) => n.id ?? 0));
      const startX = e.clientX;
      let moved = false;
      setCursorBeat(start);
      ia.current = { kind: "create", notes: made };
      requestDraw();
      if (s.view.audition) audition(pitch, velocity);

      track(
        (ev) => {
          if (!moved && Math.abs(ev.clientX - startX) <= CLICK_SLOP_PX) return;
          moved = true;
          const span = beatAtClientX(ev.clientX) - start;
          const length = clamp(ev.altKey ? span : Math.max(step, snapTo(span, step)), MIN_NOTE_LENGTH_BEATS, maxLength);
          made = made.map((n) => ({ ...n, lengthBeats: length }));
          ia.current = { kind: "create", notes: made };
          requestDraw();
        },
        () => {
          ia.current = null;
          audition(null);
          if (moved) lastLengthRef.current = made[0]?.lengthBeats ?? null;
          commit(dropOverlaps([...s.notes, ...made], ids));
        }
      );
    },
    [audition, beatAtClientX, commit, requestDraw, track]
  );

  // The ruler's pattern-end handle: drag to set the pattern length, on the
  // grid unless Alt. Notes past the new end stay; they play once the
  // pattern grows back over them.
  const beginLengthDrag = useCallback(() => {
    const s = L.current;
    let beats = s.timelineBeats;
    ia.current = { kind: "length", beats };
    requestDraw();
    track(
      (ev) => {
        const raw = beatAtClientX(ev.clientX);
        beats = Math.max(s.stepBeats, ev.altKey ? Math.max(MIN_NOTE_LENGTH_BEATS, raw) : snapTo(raw, s.stepBeats));
        ia.current = { kind: "length", beats };
        requestDraw();
      },
      () => {
        ia.current = null;
        if (Math.abs(beats - s.patternLengthBeats) > 1e-9) void commitNotes(nodeId, s.notes, beats);
        else requestDraw();
      }
    );
  }, [beatAtClientX, commitNotes, nodeId, requestDraw, track]);

  // The keyboard column: press and slide along the keys to hear them.
  const beginKeys = useCallback(
    (pitch: number) => {
      const show = (p: number | null) => {
        hoverRef.current = { noteId: null, pitch: p, region: "keys" };
        requestDraw();
      };
      audition(pitch);
      show(pitch);
      track(
        (ev) => {
          const hit = hitTest(ev.clientX, ev.clientY);
          const p = hit && hit.region !== "ruler" ? hit.pitch : undefined;
          if (p === undefined) return;
          audition(p);
          show(p);
        },
        () => audition(null)
      );
    },
    [audition, hitTest, requestDraw, track]
  );

  const beginBox = useCallback(
    (e: React.PointerEvent) => {
      const sc = scrollerRef.current;
      if (!sc) return;
      const s = L.current;
      const base = new Set(s.selection);
      const toContent = (clientX: number, clientY: number) => {
        const r = sc.getBoundingClientRect();
        return { x: clientX - r.left - KEYS_W + sc.scrollLeft, y: clientY - r.top - RULER_H + sc.scrollTop };
      };
      const p0 = toContent(e.clientX, e.clientY);
      let ids = base;
      ia.current = { kind: "box", x0: p0.x, y0: p0.y, x1: p0.x, y1: p0.y, ids };
      track(
        (ev) => {
          const p = toContent(ev.clientX, ev.clientY);
          const b0 = Math.min(p0.x, p.x) / s.pxPerBeat;
          const b1 = Math.max(p0.x, p.x) / s.pxPerBeat;
          const r0 = Math.floor(Math.min(p0.y, p.y) / s.rowPx);
          const r1 = Math.floor(Math.max(p0.y, p.y) / s.rowPx);
          ids = new Set(base);
          for (const n of s.notes) {
            const row = s.rowOf.get(n.pitch);
            if (row === undefined || row < r0 || row > r1) continue;
            if (n.startBeat < b1 && noteEnd(n) > b0) ids.add(n.id ?? 0);
          }
          ia.current = { kind: "box", x0: p0.x, y0: p0.y, x1: p.x, y1: p.y, ids };
          requestDraw();
        },
        () => {
          ia.current = null;
          setSelection(ids);
          requestDraw();
        }
      );
    },
    [requestDraw, track]
  );

  const beginSweep = useCallback(
    (first: MidiNoteDescriptor | null) => {
      const s = L.current;
      const ids = new Set<number>();
      if (first) ids.add(first.id ?? 0);
      ia.current = { kind: "sweep", ids };
      requestDraw();
      track(
        (ev) => {
          const hit = hitTest(ev.clientX, ev.clientY);
          if (hit?.region === "grid" && hit.note && !ids.has(hit.note.id ?? 0)) {
            ids.add(hit.note.id ?? 0);
            requestDraw();
          }
        },
        () => {
          ia.current = null;
          if (ids.size === 0) {
            requestDraw();
            return;
          }
          commit(s.notes.filter((n) => !ids.has(n.id ?? 0)));
        }
      );
    },
    [commit, hitTest, requestDraw, track]
  );

  const onGridPointerDown = useCallback(
    (e: React.PointerEvent<HTMLDivElement>) => {
      const sc = scrollerRef.current;
      if (!sc || e.button !== 0) return;
      const rect = sc.getBoundingClientRect();
      // The scroller's own scrollbars.
      if (e.clientX - rect.left >= sc.clientWidth || e.clientY - rect.top >= sc.clientHeight) return;
      rootRef.current?.focus({ preventScroll: true });
      const hit = hitTest(e.clientX, e.clientY);
      if (!hit) return;
      e.preventDefault();
      const s = L.current;
      const ctrl = e.ctrlKey || e.metaKey;

      if (hit.region === "ruler") {
        if (!s.inArrangement && Math.abs(hit.beat - s.timelineBeats) * s.pxPerBeat <= LENGTH_GRAB_PX) {
          beginLengthDrag();
          return;
        }
        setCursorBeat(clamp(e.altKey ? hit.beat : snapTo(hit.beat, s.stepBeats), 0, s.timelineBeats));
        return;
      }
      if (hit.region === "keys") {
        if (hit.pitch !== undefined) beginKeys(hit.pitch);
        return;
      }
      if (e.shiftKey) {
        beginSweep(hit.note);
        return;
      }
      if (hit.note) {
        if (ctrl) {
          const id = hit.note.id ?? 0;
          const next = new Set(s.selection);
          if (next.has(id)) next.delete(id);
          else next.add(id);
          setSelection(next);
          return;
        }
        beginNoteDrag(e, hit.note, hit.zone);
        return;
      }
      if (ctrl) {
        beginBox(e);
        return;
      }
      if (s.selection.size > 0) {
        setSelection(new Set());
        setCursorBeat(clamp(Math.floor(hit.beat / s.stepBeats + 1e-9) * s.stepBeats, 0, s.timelineBeats));
        return;
      }
      if (hit.pitch !== undefined && hit.beat < s.timelineBeats) beginCreate(e, hit.pitch, hit.beat);
    },
    [beginBox, beginCreate, beginKeys, beginLengthDrag, beginNoteDrag, beginSweep, hitTest]
  );

  // ---- lanes (Phase 4) ------------------------------------------------------

  const commitLanes = useCallback((next: PianoRollLane[]) => void setLaneData(nodeId, next), [nodeId, setLaneData]);

  // Note lanes edit a value of each note. Drag a stem: that note, or the
  // whole selection by the same amount. Drag empty space: a straight ramp
  // over the notes it spans, only the selected ones when there is a
  // selection.
  const beginNoteLaneEdit = useCallback(
    (e: React.PointerEvent<HTMLCanvasElement>, lane: ShownLane) => {
      const sc = scrollerRef.current;
      if (!sc) return;
      const s = L.current;
      const r = e.currentTarget.getBoundingClientRect();
      const field: "velocity" | "chance" = lane.kind === "chance" ? "chance" : "velocity";
      const floor = field === "velocity" ? 1 / 127 : 0;
      const get = (n: MidiNoteDescriptor) => (field === "velocity" ? n.velocity : (n.chance ?? 1));
      const valueAt = (clientY: number) => clamp(1 - (clientY - r.top - LANE_PAD) / Math.max(1, r.height - 2 * LANE_PAD), floor, 1);
      const beatAt = (clientX: number) => (clientX - r.left - KEYS_W + sc.scrollLeft) / s.pxPerBeat;
      const x = e.clientX - r.left;

      let grabbed: MidiNoteDescriptor | null = null;
      let bestD = 6;
      for (const n of s.notes) {
        const d = Math.abs(KEYS_W + n.startBeat * s.pxPerBeat - sc.scrollLeft - x) - (s.selection.has(n.id ?? 0) ? 0.5 : 0);
        if (d < bestD) {
          bestD = d;
          grabbed = n;
        }
      }

      let preview = s.notes;
      if (grabbed) {
        const g = grabbed;
        const ids = s.selection.has(g.id ?? 0) ? s.selection : new Set([g.id ?? 0]);
        const apply = (clientY: number) => {
          const delta = valueAt(clientY) - get(g);
          preview = setOnSelection(s.notes, ids, (n) => ({ [field]: clamp(get(n) + delta, floor, 1) }));
          ia.current = { kind: "velocity", preview };
          requestDraw();
        };
        apply(e.clientY);
        track(
          (ev) => apply(ev.clientY),
          () => {
            ia.current = null;
            commit(preview);
          }
        );
        return;
      }

      const b0 = beatAt(e.clientX);
      const v0 = valueAt(e.clientY);
      const pool = s.selection.size > 0 ? s.selection : null;
      track(
        (ev) => {
          const b1 = beatAt(ev.clientX);
          const v1 = valueAt(ev.clientY);
          const lo = Math.min(b0, b1);
          const hi = Math.max(b0, b1);
          const ids = new Set<number>();
          for (const n of s.notes) if ((!pool || pool.has(n.id ?? 0)) && n.startBeat >= lo && n.startBeat <= hi) ids.add(n.id ?? 0);
          preview = setOnSelection(s.notes, ids, (n) => {
            const t = hi > lo ? (n.startBeat - b0) / (b1 - b0) : 0;
            return { [field]: clamp(v0 + (v1 - v0) * t, floor, 1) };
          });
          ia.current = { kind: "velocity", preview, line: { key: lane.key, b0, v0, b1, v1 } };
          requestDraw();
        },
        () => {
          ia.current = null;
          if (preview !== s.notes) commit(preview);
          else requestDraw();
        }
      );
    },
    [commit, requestDraw, track]
  );

  // Curve lanes: click adds a point, drag a point moves it, Shift+click
  // removes it, drag empty space paints one point per grid step. Alt is off
  // the grid. Committed on release, one undo step.
  const beginCurveLaneEdit = useCallback(
    (e: React.PointerEvent<HTMLCanvasElement>, lane: ShownLane) => {
      const sc = scrollerRef.current;
      const data = lane.data;
      if (!sc || !data) return;
      const s = L.current;
      const r = e.currentTarget.getBoundingClientRect();
      const valueAt = (clientY: number) => clamp(1 - (clientY - r.top - LANE_PAD) / Math.max(1, r.height - 2 * LANE_PAD), 0, 1);
      const beatAt = (clientX: number) => clamp((clientX - r.left - KEYS_W + sc.scrollLeft) / s.pxPerBeat, 0, s.timelineBeats);
      const xOf = (beat: number) => r.left + KEYS_W + beat * s.pxPerBeat - sc.scrollLeft;
      const yOf = (value: number) => r.top + LANE_PAD + (1 - value) * (r.height - 2 * LANE_PAD);
      const save = (points: PianoRollLanePoint[]) => {
        ia.current = null;
        commitLanes(s.laneData.map((l) => (l.id === data.id ? { ...l, points: sortPoints(points) } : l)));
      };

      const hitIndex = data.points.findIndex((p) => Math.abs(xOf(p.beat) - e.clientX) <= 5 && Math.abs(yOf(p.value) - e.clientY) <= 5);
      if (hitIndex >= 0 && e.shiftKey) {
        save(data.points.filter((_, i) => i !== hitIndex));
        return;
      }
      if (e.shiftKey) return;

      if (hitIndex >= 0) {
        let points = data.points;
        track(
          (ev) => {
            const raw = beatAt(ev.clientX);
            const beat = ev.altKey ? raw : clamp(snapTo(raw, s.stepBeats), 0, s.timelineBeats);
            points = data.points.map((p, i) => (i === hitIndex ? { ...p, beat, value: valueAt(ev.clientY) } : p));
            ia.current = { kind: "lane", key: lane.key, points };
            requestDraw();
          },
          () => save(points)
        );
        return;
      }

      const startX = e.clientX;
      let moved = false;
      let lastBeat = beatAt(e.clientX);
      let lastValue = valueAt(e.clientY);
      let points = data.points;
      track(
        (ev) => {
          if (!moved && Math.abs(ev.clientX - startX) <= CLICK_SLOP_PX) return;
          moved = true;
          const beat = beatAt(ev.clientX);
          const value = valueAt(ev.clientY);
          const b0 = lastBeat;
          const v0 = lastValue;
          points = paintPoints(points, b0, beat, s.stepBeats, (b) => (beat === b0 ? value : v0 + ((value - v0) * (b - b0)) / (beat - b0)));
          lastBeat = beat;
          lastValue = value;
          ia.current = { kind: "lane", key: lane.key, points };
          requestDraw();
        },
        (ev) => {
          if (moved) {
            save(points);
            return;
          }
          const raw = beatAt(ev.clientX);
          const beat = ev.altKey ? raw : clamp(snapTo(raw, s.stepBeats), 0, s.timelineBeats);
          save([...data.points.filter((p) => Math.abs(p.beat - beat) > 1e-9), { beat, value: valueAt(ev.clientY) }]);
        }
      );
    },
    [commitLanes, requestDraw, track]
  );

  const onLanePointerDown = useCallback(
    (e: React.PointerEvent<HTMLCanvasElement>, key: string) => {
      if (e.button !== 0) return;
      const lane = L.current.shownLanes.find((l) => l.key === key);
      if (!lane || e.clientX - e.currentTarget.getBoundingClientRect().left < KEYS_W) return;
      rootRef.current?.focus({ preventScroll: true });
      e.preventDefault();
      if (lane.kind === "velocity" || lane.kind === "chance") beginNoteLaneEdit(e, lane);
      else beginCurveLaneEdit(e, lane);
    },
    [beginCurveLaneEdit, beginNoteLaneEdit]
  );

  // The view's lane list, with any curve lane it does not list yet.
  const laneViews = useCallback((): LaneView[] => L.current.shownLanes.map((l) => ({ key: l.key, h: l.h })), []);

  const moveLane = useCallback(
    (key: string, dir: -1 | 1) => {
      const list = laneViews();
      const i = list.findIndex((l) => l.key === key);
      const j = i + dir;
      if (i < 0 || j < 0 || j >= list.length) return;
      [list[i], list[j]] = [list[j], list[i]];
      setView((v) => ({ ...v, lanes: list }));
    },
    [laneViews]
  );

  const removeLane = useCallback(
    (key: string) => {
      if (key === "velocity") return;
      setView((v) => ({ ...v, lanes: laneViews().filter((l) => l.key !== key) }));
      const data = L.current.laneData;
      if (key.startsWith("lane:")) commitLanes(data.filter((l) => laneKey(l) !== key));
    },
    [commitLanes, laneViews]
  );

  const addLane = useCallback(
    (kind: "chance" | PianoRollLane["kind"], cc = 1) => {
      if (kind === "chance") {
        if (!laneViews().some((l) => l.key === "chance")) setView((v) => ({ ...v, lanes: [...laneViews(), { key: "chance", h: DEFAULT_LANE_H }] }));
        return;
      }
      const data = L.current.laneData;
      const id = nextLaneId(data);
      if (id === null) {
        useGraphStore.setState({ lastError: `A Piano Roll holds at most ${MAX_PIANO_ROLL_LANES} CC, bend and mod lanes.` });
        return;
      }
      // Bend starts centred, so a new lane changes nothing until drawn.
      const lane: PianoRollLane = { id, kind, cc, points: kind === 1 ? [{ beat: 0, value: 0.5 }] : [] };
      setView((v) => ({ ...v, lanes: [...laneViews(), { key: laneKey(lane), h: DEFAULT_LANE_H }] }));
      commitLanes([...data, lane]);
    },
    [commitLanes, laneViews]
  );

  const beginLaneResize = useCallback(
    (e: React.PointerEvent, key: string) => {
      e.preventDefault();
      e.stopPropagation();
      const startY = e.clientY;
      const list = laneViews();
      const lane = list.find((l) => l.key === key);
      if (!lane) return;
      const h0 = lane.h;
      track(
        (ev) => {
          // The grip is on the lane's top edge: dragging up makes it taller.
          const h = clamp(Math.round(h0 - (ev.clientY - startY)), MIN_LANE_H, MAX_LANE_H);
          setView((v) => ({ ...v, lanes: list.map((l) => (l.key === key ? { ...l, h } : l)) }));
        },
        () => {}
      );
    },
    [laneViews, track]
  );

  // The lanes have no scrollbar of their own: a wheel over them scrolls time.
  useEffect(() => {
    const box = lanesBoxRef.current;
    if (!box) return;
    function onWheel(e: WheelEvent) {
      const sc = scrollerRef.current;
      if (!sc) return;
      e.preventDefault();
      sc.scrollLeft += Math.abs(e.deltaX) > Math.abs(e.deltaY) ? e.deltaX : e.deltaY;
    }
    box.addEventListener("wheel", onWheel, { passive: false });
    return () => box.removeEventListener("wheel", onWheel);
  }, []);

  // ---- wheel zoom ----------------------------------------------------------

  useEffect(() => {
    const sc = scrollerRef.current;
    if (!sc) return;
    function onWheel(e: WheelEvent) {
      if (!sc) return;
      const zoomTime = e.ctrlKey || e.metaKey;
      const zoomRows = e.altKey && !zoomTime;
      if (!zoomTime && !zoomRows) return;
      e.preventDefault();
      const r = sc.getBoundingClientRect();
      const factor = Math.exp(-e.deltaY * 0.0015);
      const s = L.current;
      if (zoomTime) {
        const px = Math.max(0, e.clientX - r.left - KEYS_W);
        const beat = (px + sc.scrollLeft) / s.pxPerBeat;
        const next = clamp(s.pxPerBeat * factor, MIN_PX_PER_BEAT, MAX_PX_PER_BEAT);
        pendingScroll.current = { left: Math.max(0, beat * next - px) };
        setView((v) => ({ ...v, pxPerBeat: next }));
      } else {
        const py = Math.max(0, e.clientY - r.top - RULER_H);
        const rowPos = (py + sc.scrollTop) / s.rowPx;
        const next = Math.round(clamp(s.rowPx * factor, MIN_ROW_PX, MAX_ROW_PX));
        if (next === s.rowPx) return;
        pendingScroll.current = { top: Math.max(0, rowPos * next - py) };
        setView((v) => ({ ...v, rowPx: next }));
      }
      requestAnimationFrame(() => refreshHoverRef.current());
    }
    sc.addEventListener("wheel", onWheel, { passive: false });
    return () => sc.removeEventListener("wheel", onWheel);
  }, []);

  // ---- step input ----------------------------------------------------------
  // Played notes land at the cursor, one grid step long. Notes played while
  // others are held join them on the same step (a chord); the cursor moves
  // on once every key is up. Notes come from the node's MIDI In (polled)
  // and from the computer keyboard while the editor has focus.

  const stepGroup = useRef<{ beat: number } | null>(null);
  const stepKeysHeld = useRef(new Map<string, number>()); // key code -> pitch
  const stepMidiHeld = useRef(0);

  const stepPlace = useCallback(
    (played: { pitch: number; velocity: number }[]) => {
      const s = L.current;
      if (played.length === 0) return;
      const beat = stepGroup.current?.beat ?? s.cursorBeat;
      if (beat >= s.timelineBeats - 1e-9) return;
      stepGroup.current = { beat };
      const base = freshNotes();
      let id = nextNoteId(base);
      const lengthBeats = Math.max(MIN_NOTE_LENGTH_BEATS, Math.min(s.stepBeats, s.timelineBeats - beat));
      const added = played
        .filter((p) => p.pitch >= 0 && p.pitch <= 127)
        .map((p) => ({ id: id++, pitch: p.pitch, startBeat: beat, lengthBeats, velocity: clamp(p.velocity, 1 / 127, 1) }));
      commit(dropOverlaps([...base, ...added], new Set(added.map((n) => n.id))));
    },
    [commit, freshNotes]
  );

  const stepAdvance = useCallback(() => {
    const g = stepGroup.current;
    if (!g) return;
    stepGroup.current = null;
    const s = L.current;
    setCursorBeat(Math.min(s.timelineBeats, g.beat + s.stepBeats));
  }, []);

  const stepReleaseKeys = useCallback(() => {
    for (const pitch of stepKeysHeld.current.values()) void bridge.previewPianoRollNote(nodeId, pitch, 0, false);
    stepKeysHeld.current.clear();
    if (stepMidiHeld.current === 0) stepAdvance();
  }, [nodeId, stepAdvance]);

  useEffect(() => {
    if (!view.step) return;
    let alive = true;
    let busy = false;
    // Whatever arrived before step input was turned on is dropped.
    void bridge.takePianoRollInputNotes(nodeId);
    const timer = window.setInterval(() => {
      if (busy) return;
      busy = true;
      void bridge
        .takePianoRollInputNotes(nodeId)
        .then((r) => {
          if (!alive || !r) return;
          if (r.notes.length > 0) stepPlace(r.notes);
          stepMidiHeld.current = r.held;
          if (r.held === 0 && stepKeysHeld.current.size === 0) stepAdvance();
        })
        .finally(() => {
          busy = false;
        });
    }, 30);
    return () => {
      alive = false;
      window.clearInterval(timer);
      stepGroup.current = null;
    };
  }, [view.step, nodeId, stepPlace, stepAdvance]);

  // ---- keys --------------------------------------------------------------

  const onKeyUp = useCallback(
    (e: React.KeyboardEvent) => {
      const pitch = stepKeysHeld.current.get(e.code);
      if (pitch === undefined) return;
      stepKeysHeld.current.delete(e.code);
      void bridge.previewPianoRollNote(nodeId, pitch, 0, false);
      if (stepKeysHeld.current.size === 0 && stepMidiHeld.current === 0) stepAdvance();
      e.stopPropagation();
    },
    [nodeId, stepAdvance]
  );

  const onKeyDown = useCallback(
    (e: React.KeyboardEvent) => {
      const target = e.target as HTMLElement;
      if (target.closest("input, textarea, select, [contenteditable='true']")) return;
      const s = L.current;
      const ctrl = e.ctrlKey || e.metaKey;
      const key = e.key.toLowerCase();
      const sel = s.selection;
      let handled = true;

      const stepOffset = s.view.step && !ctrl && !e.altKey ? STEP_KEY_OFFSETS[e.code] : undefined;
      if (stepOffset !== undefined) {
        if (!e.repeat && !stepKeysHeld.current.has(e.code)) {
          const pitch = clamp(s.view.stepOctave + stepOffset, 0, 127);
          stepKeysHeld.current.set(e.code, pitch);
          void bridge.previewPianoRollNote(nodeId, pitch, DEFAULT_VELOCITY_MIDI / 127, true);
          stepPlace([{ pitch, velocity: DEFAULT_VELOCITY_MIDI / 127 }]);
        }
      } else if (s.view.step && !ctrl && (e.code === "KeyZ" || e.code === "KeyX")) {
        const octave = clamp(s.view.stepOctave + (e.code === "KeyZ" ? -12 : 12), 0, 108);
        setView((v) => ({ ...v, stepOctave: octave }));
      } else if (s.view.step && sel.size === 0 && !ctrl && (e.key === "ArrowLeft" || e.key === "ArrowRight" || e.key === "Backspace")) {
        const back = e.key !== "ArrowRight";
        setCursorBeat(clamp(s.cursorBeat + (back ? -s.stepBeats : s.stepBeats), 0, s.timelineBeats));
      } else if (e.key === "Delete" || e.key === "Backspace") {
        if (sel.size > 0) commit(s.notes.filter((n) => !sel.has(n.id ?? 0)));
      } else if (e.key === "Escape") {
        if (sel.size === 0) handled = false;
        else setSelection(new Set());
      } else if (ctrl && key === "a") {
        setSelection(new Set(s.notes.map((n) => n.id ?? 0)));
      } else if (ctrl && (key === "c" || key === "x")) {
        if (copyNotes(s.notes, sel) && key === "x") commit(s.notes.filter((n) => !sel.has(n.id ?? 0)));
      } else if (ctrl && key === "v") {
        const clip = readClipboard();
        if (clip) {
          const pasted = pasteNotes(s.notes, clip, s.cursorBeat, s.timelineBeats);
          if (pasted.ids.size > 0) {
            commit(pasted.notes);
            setSelection(pasted.ids);
            setCursorBeat(Math.min(s.timelineBeats, s.cursorBeat + Math.max(s.stepBeats, clip.spanBeats)));
          }
        }
      } else if (ctrl && key === "d") {
        const dup = duplicateNotes(s.notes, sel, s.stepBeats, s.timelineBeats);
        if (dup && dup.ids.size > 0) {
          commit(dup.notes);
          setSelection(dup.ids);
        }
      } else if (e.key === "ArrowLeft" || e.key === "ArrowRight") {
        if (ctrl) handled = false;
        else if (sel.size > 0) {
          const amount = (e.shiftKey ? 1 : s.stepBeats) * (e.key === "ArrowLeft" ? -1 : 1);
          const next = shiftNotes(s.notes, sel, amount, s.timelineBeats);
          if (next !== s.notes) commit(dropOverlaps(next, sel));
        }
      } else if (e.key === "ArrowUp" || e.key === "ArrowDown") {
        if (sel.size > 0) {
          // By scale degree when the node has a scale; Alt forces semitones,
          // Ctrl or Shift an octave.
          const dir = e.key === "ArrowDown" ? -1 : 1;
          const next =
            ctrl || e.shiftKey
              ? transposeNotes(s.notes, sel, 12 * dir)
              : transposeByDegrees(s.notes, sel, dir, e.altKey ? null : scaleMask(s.view));
          if (next !== s.notes) commit(dropOverlaps(next, sel));
        }
      } else if (key === "q" && !ctrl && !e.altKey) {
        if (sel.size > 0) commit(dropOverlaps(quantizeNotes(s.notes, sel, s.stepBeats, s.view.quantizeStrength, s.view.quantizeSwing), sel));
      } else {
        handled = false;
      }
      if (handled) {
        e.preventDefault();
        e.stopPropagation();
      }
    },
    [commit, nodeId, stepPlace]
  );

  // A scroll or zoom moves the grid under a still pointer.
  const refreshHover = useCallback(() => {
    const p = lastPointer.current;
    if (p && hoverRef.current) updateHover({ ...p, ctrlKey: false, shiftKey: false, metaKey: false });
  }, [updateHover]);
  const refreshHoverRef = useRef(refreshHover);
  refreshHoverRef.current = refreshHover;

  // Modifier changes swap the hover cursor without a pointer move.
  useEffect(() => {
    function onKey(e: KeyboardEvent) {
      if (e.key !== "Shift" && e.key !== "Control" && e.key !== "Meta") return;
      const p = lastPointer.current;
      if (p && hoverRef.current) updateHover({ ...p, ctrlKey: e.ctrlKey, shiftKey: e.shiftKey, metaKey: e.metaKey });
    }
    window.addEventListener("keydown", onKey);
    window.addEventListener("keyup", onKey);
    return () => {
      window.removeEventListener("keydown", onKey);
      window.removeEventListener("keyup", onKey);
    };
  }, [updateHover]);

  // ---- file drop -------------------------------------------------------------

  const [fileDragOver, setFileDragOver] = useState(false);
  const onFileDragOver = (e: React.DragEvent) => {
    if (!isExternalFileDrag(e.dataTransfer)) return;
    e.preventDefault();
    e.dataTransfer.dropEffect = "copy";
    setFileDragOver(true);
  };
  const onFileDrop = (e: React.DragEvent) => {
    if (!isExternalFileDrag(e.dataTransfer)) return;
    e.preventDefault();
    setFileDragOver(false);
    const file = findDroppedMidiFile(e.dataTransfer);
    if (!file) return;
    void (async () => {
      const path = await stageDroppedMidiFile(file);
      if (!path) {
        useGraphStore.setState({ lastError: `"${file.name}" is not a MIDI file Loom can read.` });
        return;
      }
      await importPianoRollMidi(nodeId, path);
    })();
  };

  // ---- sub-bar edits ---------------------------------------------------------

  const editSelection = useCallback(
    (patch: (n: MidiNoteDescriptor, sum: SelectionSummary) => Partial<MidiNoteDescriptor>) => {
      const s = L.current;
      const sum = summarize(s.notes, s.selection);
      if (!sum) return;
      commit(dropOverlaps(setOnSelection(s.notes, s.selection, (n) => patch(n, sum)), s.selection));
    },
    [commit]
  );

  const contentW = timelineBeats * pxPerBeat + Math.max(48, size.w * 0.25);
  const contentH = pitches.length * rowPx;

  // ---- scope: the selection, or every note when nothing is selected --------

  const scopeIds = useCallback((): Set<number> => {
    const s = L.current;
    return s.selection.size > 0 ? s.selection : new Set(s.notes.map((n) => n.id ?? 0));
  }, []);

  const applyToScope = useCallback(
    (fn: TransformFn) => {
      const s = L.current;
      const ids = scopeIds();
      if (ids.size === 0) return;
      commit(dropOverlaps(fn(s.notes, ids, s), ids));
    },
    [commit, scopeIds]
  );

  const quantizeScope = useCallback(
    () => applyToScope((n, ids, s) => quantizeNotes(n, ids, s.stepBeats, s.view.quantizeStrength, s.view.quantizeSwing)),
    [applyToScope]
  );

  const editActions = useMemo<EditActions>(
    () => ({
      copy: () => void copyNotes(L.current.notes, scopeIds()),
      paste: () => {
        const s = L.current;
        const clip = readClipboard();
        if (!clip) return;
        const pasted = pasteNotes(s.notes, clip, s.cursorBeat, s.timelineBeats);
        if (pasted.ids.size === 0) return;
        commit(pasted.notes);
        setSelection(pasted.ids);
        setCursorBeat(Math.min(s.timelineBeats, s.cursorBeat + Math.max(s.stepBeats, clip.spanBeats)));
      },
      duplicate: () => {
        const s = L.current;
        const dup = duplicateNotes(s.notes, scopeIds(), s.stepBeats, s.timelineBeats);
        if (!dup || dup.ids.size === 0) return;
        commit(dup.notes);
        setSelection(dup.ids);
      },
      selectAll: () => setSelection(new Set(L.current.notes.map((n) => n.id ?? 0))),
      remove: () => {
        const ids = scopeIds();
        commit(L.current.notes.filter((n) => !ids.has(n.id ?? 0)));
      },
    }),
    [commit, scopeIds]
  );

  const rootW = useElementWidth(rootRef);
  const compact = rootW > 0 && rootW < DOCK_COMPACT_PX;
  const narrow = rootW > 0 && rootW < DOCK_NARROW_PX;

  const gridLabel = GRID_OPTIONS.find((o) => o.stepsPerBeat === view.stepsPerBeat)?.label ?? "1/16";
  const keyValue =
    (view.scaleMode < 0 ? "No scale" : `${NOTE_NAMES[view.scaleRoot]} ${SCALE_LABELS[view.scaleMode]}`) +
    (view.chord !== "off" ? ` · ${CHORD_LABELS[view.chord]}` : "");
  const ghostName = view.ghostNodeId !== null ? ghostChoices.find((g) => g.value === view.ghostNodeId)?.label : undefined;
  const viewValue =
    (view.fold === "off" ? "All rows" : view.fold === "notes" ? "Fold notes" : "Fold key") + (ghostName ? ` · Ghost ${ghostName}` : "");

  const foldOptions: { value: FoldMode; label: string; hint: string }[] = [
    { value: "off", label: "All rows", hint: "Show every pitch row" },
    { value: "notes", label: "Notes", hint: "Hide rows with no notes" },
    ...(mask !== null ? [{ value: "key" as FoldMode, label: "Key", hint: "Only the scale's rows" }] : []),
  ];
  const viewSettings = (
    <>
      <DockPopSection title="Rows">
        <DockSegmented options={foldOptions} value={view.fold} onChange={(fold) => setView((cur) => ({ ...cur, fold }))} />
      </DockPopSection>
      {ghostChoices.length > 0 && (
        <DockPopSection title="Ghost notes">
          <DockChoiceList
            options={[{ value: -1, label: "None" }, ...ghostChoices]}
            value={view.ghostNodeId !== null && ghostChoices.some((g) => g.value === view.ghostNodeId) ? view.ghostNodeId : -1}
            onChange={(v) => setView((cur) => ({ ...cur, ghostNodeId: v < 0 ? null : v }))}
          />
          <div className="dock-pop-note">Another Piano Roll's notes, drawn as outlines.</div>
        </DockPopSection>
      )}
    </>
  );
  const fitHint = "Fit the whole pattern in the width   [Ctrl]+[Wheel]: zoom time   [Alt]+[Wheel]: zoom rows";
  const fitView = () => setView((cur) => ({ ...cur, pxPerBeat: undefined }));

  const onStart = (beats: number) =>
    editSelection((n, sum) => ({ startBeat: clamp(n.startBeat + beats - sum.start, 0, Math.max(0, timelineBeats - n.lengthBeats)) }));
  const onLength = (beats: number) =>
    editSelection((n) => ({ lengthBeats: clamp(beats, MIN_NOTE_LENGTH_BEATS, Math.max(MIN_NOTE_LENGTH_BEATS, timelineBeats - n.startBeat)) }));
  const onVelocity = (midi: number) => editSelection(() => ({ velocity: clamp(midi, 1, 127) / 127 }));
  const onChance = (pct: number) => editSelection(() => ({ chance: clamp(pct, 0, 100) / 100 }));

  const selectionFields = summary && (
    <>
      <DockField
        label="Start"
        width="4.5rem"
        value={formatPosition16(summary.start)}
        hint="Where the first selected note starts, bar.beat.16   The others keep their offsets"
        onCommit={(t) => {
          const v = parse16(t, true);
          if (v !== null) onStart(Math.max(0, v));
        }}
      />
      <DockField
        label="Length"
        width="4.5rem"
        value={summary.length === null ? "mixed" : formatLength16(summary.length)}
        hint="Every selected note's length, bars.beats.16ths   Type a number for beats"
        onCommit={(t) => {
          const v = parse16(t, false);
          if (v !== null && v > 0) onLength(v);
        }}
      />
      <span className="piano-roll-editor__readout" data-hint="Pitch span of the selection   [Up] [Down]: transpose   [Ctrl]+[Up] [Down]: an octave">
        <span className="dock-field-label">Pitch</span>
        {rangeText(summary.lowPitch, summary.highPitch, pitchName)}
      </span>
      <DockField
        label="Velocity"
        width="5.5rem"
        value={rangeText(summary.lowVelocity, summary.highVelocity, (v) => String(normalizedToMidiVelocity(v)))}
        hint="Every selected note's velocity, 1 to 127"
        onCommit={(t) => {
          const v = Number(t);
          if (Number.isFinite(v)) onVelocity(Math.round(v));
        }}
      />
      <DockField
        label="Chance"
        width="5.5rem"
        value={rangeText(summary.lowChance, summary.highChance, (v) => `${Math.round(v * 100)}%`)}
        hint="How often each selected note plays, 0 to 100%"
        onCommit={(t) => {
          const v = Number(t.replace("%", ""));
          if (Number.isFinite(v)) onChance(v);
        }}
      />
    </>
  );
  const scopeText = summary
    ? `${summary.count} ${summary.count === 1 ? "note" : "notes"}`
    : notes.length === 0
      ? "No notes"
      : `All notes · ${notes.length}`;
  const scopeHint = summary
    ? "The selection: Quantize, Transform and Edit act on it"
    : "Nothing selected: Quantize, Transform and Edit act on every note   [Click] a note or [Ctrl]+[Drag] a box to select";

  return (
    <div
      ref={rootRef}
      tabIndex={-1}
      onKeyDown={onKeyDown}
      onKeyUp={onKeyUp}
      onBlur={(e) => {
        if (!e.currentTarget.contains(e.relatedTarget as Node | null)) stepReleaseKeys();
      }}
      className={`piano-roll-editor${fileDragOver ? " piano-roll-editor--drop" : ""}`}
      onDragOver={onFileDragOver}
      onDragLeave={(e) => {
        if (!e.currentTarget.contains(e.relatedTarget as Node | null)) setFileDragOver(false);
      }}
      onDrop={onFileDrop}
    >
      <DockHeader
        meta={
          <>
            {inArrangement && (
              <span>
                {timelineBeats} {timelineBeats === 1 ? "beat" : "beats"}
              </span>
            )}
            <span>
              {notes.length} {notes.length === 1 ? "note" : "notes"}
            </span>
          </>
        }
        tools={
          <>
            <ArrangementBadge nodeId={nodeId} />
            <PianoRollArmButton nodeId={nodeId} />
            <button
              type="button"
              onClick={() => setView((cur) => ({ ...cur, audition: !cur.audition }))}
              aria-pressed={view.audition}
              className={chipButtonClass(view.audition ? "selected" : "neutral")}
              data-hint="Hear: notes play through the node while you add or move them. The keys always play"
            >
              Hear
            </button>
            <button
              type="button"
              onClick={() => {
                setView((cur) => ({ ...cur, step: !cur.step }));
                rootRef.current?.focus({ preventScroll: true });
              }}
              aria-pressed={view.step}
              className={chipButtonClass(view.step ? "selected" : "neutral")}
              data-hint={`Step input: notes played on MIDI In or the keyboard land at the cursor   [A]-[K]: C to C   [W] [E] [T] [Y] [U]: sharps   [Z] [X]: octave, now ${pitchName(view.stepOctave)}   [Backspace]: step back`}
            >
              {view.step ? `Step ${pitchName(view.stepOctave)}` : "Step"}
            </button>
            <DockSeparator />
            <DockMenu
              label="Pattern"
              value={inArrangement ? gridLabel : `${barsText(patternLengthBeats)} · ${gridLabel}`}
              compact={compact}
              hint="The pattern's length and the grid notes snap to"
            >
              {!inArrangement && (
                <DockPopSection title="Length">
                  <DockPopRow>
                    <DockField
                      value={formatLength16(patternLengthBeats)}
                      width="5rem"
                      suffix="bars.beats.16ths"
                      hint="The pattern's length, bars.beats.16ths   Type a number for beats   [Drag] the end tab on the ruler"
                      onCommit={(t) => {
                        const beats = parse16(t, false);
                        if (beats !== null && Number.isFinite(beats) && beats >= SIXTEENTH_BEATS) void commitNotes(nodeId, notes, beats);
                      }}
                    />
                  </DockPopRow>
                </DockPopSection>
              )}
              <DockPopSection title="Grid">
                <DockSegmented
                  options={GRID_OPTIONS.map((o) => ({ value: o.stepsPerBeat, label: o.label }))}
                  value={view.stepsPerBeat}
                  onChange={(v) => setView((cur) => ({ ...cur, stepsPerBeat: v }))}
                  hint="What notes snap to while you add, move or quantize them   [Alt]: off the grid"
                />
                {inArrangement && <div className="dock-pop-note">In the Arrangement, its clips set the length.</div>}
              </DockPopSection>
            </DockMenu>
            <DockMenu label="Key" value={keyValue} compact={compact} hint="Scale root, scale and chord drawing">
              <DockPopSection title="Root">
                <DockRootGrid names={NOTE_NAMES} value={view.scaleRoot} onChange={(root) => setView((cur) => ({ ...cur, scaleRoot: root }))} />
              </DockPopSection>
              <DockPopSection title="Scale">
                <DockChoiceList
                  options={[
                    { value: -1, label: "No scale" },
                    ...SCALE_LABELS.map((label, i) => ({ value: i, label })).filter((o) => SCALE_INTERVALS[o.value] !== null),
                  ]}
                  value={view.scaleMode}
                  onChange={(v) => setView((cur) => ({ ...cur, scaleMode: v, fold: v < 0 && cur.fold === "key" ? "off" : cur.fold }))}
                />
              </DockPopSection>
              <DockPopSection title="Draw">
                <DockSegmented
                  options={CHORD_SHAPES.map((shape) => ({ value: shape, label: CHORD_LABELS[shape] }))}
                  value={view.chord}
                  onChange={(chord) => setView((cur) => ({ ...cur, chord }))}
                  hint="A click on the grid adds this shape, in key"
                />
                <div className="dock-pop-note">A guide for writing. It does not change the sound.</div>
              </DockPopSection>
            </DockMenu>
            {!narrow && (
              <>
                <DockMenu label="View" value={viewValue} compact={compact} hint="Which rows show, and another Piano Roll as ghost notes">
                  {viewSettings}
                </DockMenu>
                <button type="button" onClick={fitView} className={chipButtonClass("neutral")} data-hint={fitHint}>
                  Fit
                </button>
              </>
            )}
            <DockSeparator />
            <DockMenu value="···" className="dock-menu--more" hint={narrow ? "More: view, Fit, MIDI files" : "More: import and export MIDI files"}>
              {narrow && (
                <>
                  {viewSettings}
                  <DockPopSection title="Zoom">
                    <DockMenuItem label="Fit the pattern" hint={fitHint} onSelect={fitView} />
                  </DockPopSection>
                </>
              )}
              <DockPopSection title="MIDI file">
                <DockMenuItem label="Import MIDI…" hint="Replace this pattern with a Standard MIDI File   Dropping a .mid file here works too" onSelect={() => void importPianoRollMidi(nodeId)} />
                <DockMenuItem label="Export MIDI…" hint="Save this pattern as a Standard MIDI File" onSelect={() => void exportPianoRollMidi(nodeId)} />
              </DockPopSection>
            </DockMenu>
          </>
        }
      />

      <div className="dock-subbar piano-roll-editor__subbar">
        {narrow && summary ? (
          <>
            <DockMenu value={scopeText} hint="The selection's start, length, velocity and chance">
              <DockPopSection title="Selection">
                <div className="piano-roll-editor__fields-pop">{selectionFields}</div>
              </DockPopSection>
            </DockMenu>
            <DockScope text="" selected hint={scopeHint} onClear={() => setSelection(new Set())} />
          </>
        ) : (
          <DockScope text={scopeText} selected={summary !== null} hint={scopeHint} onClear={() => setSelection(new Set())} />
        )}
        {summary && !narrow && (
          <>
            <DockSeparator />
            {selectionFields}
          </>
        )}
        {!summary && notes.length > 0 && !narrow && (
          <>
            <DockSeparator />
            <span className="dock-subbar__note">Click a note, or Ctrl+drag a box</span>
          </>
        )}
        <span className="dock-subbar__spacer" />
        <button
          type="button"
          className={chipButtonClass("neutral")}
          disabled={notes.length === 0}
          onClick={quantizeScope}
          data-hint={`Snap ${summary ? "the selected" : "every"} start to the grid, at the Transform menu's strength and swing   [Q]`}
        >
          Quantize
        </button>
        <TransformMenu
          view={view}
          disabled={notes.length === 0}
          onSettings={(patch) => setView((cur) => ({ ...cur, ...patch }))}
          apply={applyToScope}
        />
        <EditMenu hasSelection={summary !== null} hasNotes={notes.length > 0} actions={editActions} />
      </div>

      <div ref={stageRef} className="piano-roll-editor__stage">
        <canvas ref={canvasRef} className="piano-roll-editor__canvas" />
        <div ref={playheadRef} className="piano-roll-editor__playhead" style={{ top: RULER_H }} />
        <div
          ref={scrollerRef}
          className="piano-roll-editor__scroller"
          onScroll={() => {
            requestDraw();
            scheduleViewSave();
            refreshHoverRef.current();
          }}
          onPointerDown={onGridPointerDown}
          onPointerMove={(e) => {
            lastPointer.current = { clientX: e.clientX, clientY: e.clientY };
            updateHover(e);
          }}
          onPointerLeave={onPointerLeave}
        >
          <div style={{ width: KEYS_W + contentW, height: RULER_H + contentH }} />
        </div>
      </div>

      <div ref={lanesBoxRef} className="piano-roll-editor__lanes">
        {shownLanes.map((lane, i) => (
          <div key={lane.key} className={`piano-roll-editor__lane piano-roll-editor__lane--${lane.kind}`} style={{ height: lane.h }}>
            <canvas
              ref={(el) => {
                if (el) laneCanvases.current.set(lane.key, el);
                else laneCanvases.current.delete(lane.key);
              }}
              className="piano-roll-editor__lane-canvas"
              onPointerDown={(e) => onLanePointerDown(e, lane.key)}
              data-hint={LANE_HINTS[lane.kind]}
            />
            <div className="piano-roll-editor__lane-head">
              <span className="piano-roll-editor__lane-label">{lane.label}</span>
              <span className="piano-roll-editor__lane-tools">
                <button type="button" disabled={i === 0} onClick={() => moveLane(lane.key, -1)} data-hint="Move this lane up" aria-label="Move up">
                  ▴
                </button>
                <button
                  type="button"
                  disabled={i === shownLanes.length - 1}
                  onClick={() => moveLane(lane.key, 1)}
                  data-hint="Move this lane down"
                  aria-label="Move down"
                >
                  ▾
                </button>
                {lane.kind !== "velocity" && (
                  <button
                    type="button"
                    onClick={() => removeLane(lane.key)}
                    data-hint={lane.kind === "chance" ? "Hide the Chance lane. The notes keep their chance" : "Remove this lane and its curve"}
                    aria-label="Remove"
                  >
                    ×
                  </button>
                )}
              </span>
            </div>
            <div className="piano-roll-editor__lane-grip" onPointerDown={(e) => beginLaneResize(e, lane.key)} data-hint="[Drag] to resize the lane" />
          </div>
        ))}
        <div ref={lanePlayheadRef} className="piano-roll-editor__playhead" style={{ top: 0 }} />
      </div>
      <div className="piano-roll-editor__lane-foot">
        <LaneMenu hasChance={shownLanes.some((l) => l.kind === "chance")} onAdd={addLane} />
      </div>
    </div>
  );
}

// "2 bars", "3 beats", or bars.beats.16ths for anything in between.
function barsText(beats: number): string {
  const bars = beats / 4;
  if (Math.abs(bars - Math.round(bars)) < 1e-9) return `${Math.round(bars)} ${Math.round(bars) === 1 ? "bar" : "bars"}`;
  if (Math.abs(beats - Math.round(beats)) < 1e-9) return `${Math.round(beats)} beats`;
  return formatLength16(beats);
}

// ---- menus -------------------------------------------------------------------

interface EditActions {
  copy: () => void;
  paste: () => void;
  duplicate: () => void;
  selectAll: () => void;
  remove: () => void;
}

// Copy, paste and friends, with the shortcuts that do the same. Without a
// selection they take every note.
function EditMenu({ hasSelection, hasNotes, actions }: { hasSelection: boolean; hasNotes: boolean; actions: EditActions }) {
  const what = hasSelection ? "the selected notes" : "every note";
  return (
    <DockMenu value="Edit" hint="Copy, paste, duplicate, select, delete, with their shortcuts">
      {() => (
        <>
          <DockMenuItem label="Copy" shortcut="Ctrl+C" disabled={!hasNotes} hint={`Copy ${what}`} onSelect={actions.copy} />
          <DockMenuItem label="Paste" shortcut="Ctrl+V" disabled={readClipboard() === null} hint="Paste at the cursor, the last clicked beat" onSelect={actions.paste} />
          <DockMenuItem label="Duplicate" shortcut="Ctrl+D" disabled={!hasNotes} hint={`Repeat ${what} right after themselves`} onSelect={actions.duplicate} />
          <DockMenuItem label="Select all" shortcut="Ctrl+A" disabled={!hasNotes} onSelect={actions.selectAll} />
          <DockMenuItem label={hasSelection ? "Delete" : "Delete all"} shortcut={hasSelection ? "Del" : undefined} disabled={!hasNotes} hint={`Remove ${what}`} onSelect={actions.remove} />
        </>
      )}
    </DockMenu>
  );
}

// "+ Lane" at the foot of the lanes: Chance, a CC, pitch bend or a mod lane.
function LaneMenu({ hasChance, onAdd }: { hasChance: boolean; onAdd: (kind: "chance" | PianoRollLane["kind"], cc?: number) => void }) {
  return (
    <DockMenu value="+ Lane" hint="Add a lane under the notes: Chance, a MIDI CC, pitch bend, or a mod lane with its own Control out">
      {!hasChance && (
        <DockPopSection title="Notes">
          <DockMenuItem label="Chance" hint="How often each note plays" onSelect={() => onAdd("chance")} />
        </DockPopSection>
      )}
      <DockPopSection title="Curves">
        <DockMenuItem label="Mod lane" hint="A curve on its own purple Control out" onSelect={() => onAdd(2)} />
        <DockMenuItem label="Pitch bend" onSelect={() => onAdd(1)} />
        {COMMON_CCS.map(([cc, name]) => (
          <DockMenuItem key={cc} label={`CC ${cc} ${name}`} onSelect={() => onAdd(0, cc)} />
        ))}
        <DockPopRow>
          <LaneCcField onPick={(cc) => onAdd(0, cc)} />
        </DockPopRow>
      </DockPopSection>
    </DockMenu>
  );
}

function LaneCcField({ onPick }: { onPick: (cc: number) => void }) {
  const close = useDockMenuClose();
  return (
    <DockField
      label="Other CC"
      value=""
      width="3.5rem"
      hint="Any CC number, 0 to 127   [Enter] adds it"
      onCommit={(t) => {
        const n = Number(t);
        if (!Number.isInteger(n) || n < 0 || n > 127) return;
        onPick(n);
        close();
      }}
    />
  );
}

type TransformFn = (notes: MidiNoteDescriptor[], ids: Set<number>, s: { stepBeats: number; timelineBeats: number; view: PianoRollEditorView }) => MidiNoteDescriptor[];

// Transforms on the scope. Each item is one edit and one undo step;
// transposes and inversions stay in the node's scale when it has one.
// Sections match the Sequencer's Transform menu: Time, Pitch, Order, Dynamics.
function TransformMenu({
  view,
  disabled,
  onSettings,
  apply,
}: {
  view: PianoRollEditorView;
  disabled: boolean;
  onSettings: (patch: Partial<PianoRollEditorView>) => void;
  apply: (fn: TransformFn) => void;
}) {
  const keyed = scaleMask(view) !== null;
  const unit = keyed ? "degree" : "semitone";
  const item = (label: string, hint: string, fn: TransformFn, shortcut?: string) => (
    <DockMenuItem label={label} shortcut={shortcut} hint={hint} onSelect={() => apply(fn)} />
  );
  return (
    <DockMenu value="Transform" disabled={disabled} hint="Quantize with strength and swing, humanize, legato, transpose, invert, reverse, velocity ramps">
      <DockPopSection title="Time">
        <DockPopRow>
          <PercentField label="Strength" value={view.quantizeStrength} onChange={(v) => onSettings({ quantizeStrength: v })} hint="How far Quantize pulls starts toward the grid" />
          <PercentField label="Swing" value={view.quantizeSwing} onChange={(v) => onSettings({ quantizeSwing: v })} hint="How late Quantize puts the off-beats" />
        </DockPopRow>
        {item("Quantize", "Starts toward the grid by Strength, off-beats late by Swing", (n, ids, s) => quantizeNotes(n, ids, s.stepBeats, s.view.quantizeStrength, s.view.quantizeSwing), "Q")}
        {item("Humanize", "Small random shifts of start and velocity", (n, ids, s) => humanizeNotes(n, ids, s.stepBeats, s.timelineBeats))}
        {item("Legato", "Each note lasts until the next one starts", (n, ids) => legatoNotes(n, ids))}
      </DockPopSection>
      <DockPopSection title="Pitch">
        {item(`Up a ${unit}`, keyed ? "In key" : "One semitone", (n, ids, s) => transposeByDegrees(n, ids, 1, scaleMask(s.view)), "↑")}
        {item(`Down a ${unit}`, keyed ? "In key" : "One semitone", (n, ids, s) => transposeByDegrees(n, ids, -1, scaleMask(s.view)), "↓")}
        {item("Up an octave", "Twelve semitones", (n, ids) => transposeNotes(n, ids, 12), "Ctrl+↑")}
        {item("Down an octave", "Twelve semitones", (n, ids) => transposeNotes(n, ids, -12), "Ctrl+↓")}
        {item("Invert", keyed ? "Turn the pitches upside down, in key" : "Turn the pitches upside down", (n, ids, s) => invertNotes(n, ids, scaleMask(s.view)))}
      </DockPopSection>
      <DockPopSection title="Order">{item("Reverse", "Play them backwards", (n, ids) => reverseNotes(n, ids))}</DockPopSection>
      <DockPopSection title="Dynamics">
        {item("Ramp velocity up", "From 32 to 127 across them", (n, ids) => rampVelocity(n, ids, 32 / 127, 1))}
        {item("Ramp velocity down", "From 127 to 32 across them", (n, ids) => rampVelocity(n, ids, 1, 32 / 127))}
      </DockPopSection>
    </DockMenu>
  );
}

function PercentField({ label, value, hint, onChange }: { label: string; value: number; hint: string; onChange: (v: number) => void }) {
  return (
    <DockField
      label={label}
      value={`${Math.round(value * 100)}%`}
      width="3.25rem"
      hint={hint}
      onCommit={(t) => {
        const v = Number(t.replace("%", ""));
        if (Number.isFinite(v)) onChange(clamp(v, 0, 100) / 100);
      }}
    />
  );
}

function rangeText(lo: number, hi: number, fmt: (v: number) => string): string {
  return fmt(lo) === fmt(hi) ? fmt(lo) : `${fmt(lo)} to ${fmt(hi)}`;
}

// ---- painters ----------------------------------------------------------------

type PaintState = {
  notes: MidiNoteDescriptor[];
  selection: Set<number>;
  pitches: number[];
  rowOf: Map<number, number>;
  pxPerBeat: number;
  rowPx: number;
  stepBeats: number;
  timelineBeats: number;
  cursorBeat: number;
  barStarts: number[];
  view: PianoRollEditorView;
  ghostNotes: MidiNoteDescriptor[];
  inArrangement: boolean;
};

function fitCanvas(canvas: HTMLCanvasElement, w: number, h: number): CanvasRenderingContext2D | null {
  const dpr = window.devicePixelRatio || 1;
  const bw = Math.max(1, Math.round(w * dpr));
  const bh = Math.max(1, Math.round(h * dpr));
  if (canvas.width !== bw || canvas.height !== bh) {
    canvas.width = bw;
    canvas.height = bh;
  }
  const ctx = canvas.getContext("2d");
  if (!ctx) return null;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return ctx;
}

// The note list as currently shown: a drag or a velocity edit in progress
// replaces it, a new note is added to it.
function shownNotes(s: PaintState, act: Interaction | null): MidiNoteDescriptor[] {
  if (act?.kind === "drag" || act?.kind === "velocity") return act.preview;
  if (act?.kind === "create") return [...s.notes, ...act.notes];
  return s.notes;
}

function shownSelection(s: PaintState, act: Interaction | null): Set<number> {
  return act?.kind === "box" ? act.ids : s.selection;
}

function paintGrid(
  canvas: HTMLCanvasElement,
  sc: HTMLDivElement,
  s: PaintState,
  act: Interaction | null,
  hover: { noteId: number | null; pitch: number | null; region: string } | null
): void {
  const W = sc.clientWidth;
  const H = sc.clientHeight;
  canvas.style.width = `${sc.offsetWidth}px`;
  canvas.style.height = `${sc.offsetHeight}px`;
  const ctx = fitCanvas(canvas, sc.offsetWidth, sc.offsetHeight);
  if (!ctx) return;
  const sl = sc.scrollLeft;
  const st = sc.scrollTop;
  const ppb = s.pxPerBeat;
  const rp = s.rowPx;
  const xOf = (beat: number) => KEYS_W + beat * ppb - sl;
  const yOfRow = (row: number) => RULER_H + row * rp - st;
  const firstRow = Math.max(0, Math.floor(st / rp));
  const lastRow = Math.min(s.pitches.length - 1, Math.floor((st + H - RULER_H) / rp));
  const endX = xOf(s.timelineBeats);
  const mask = scaleMask(s.view);

  ctx.clearRect(0, 0, canvas.width, canvas.height);
  ctx.fillStyle = tokenColor("neutral-900");
  ctx.fillRect(0, 0, W, H);

  // Rows.
  ctx.save();
  ctx.beginPath();
  ctx.rect(KEYS_W, RULER_H, W - KEYS_W, H - RULER_H);
  ctx.clip();
  for (let row = firstRow; row <= lastRow; row++) {
    const p = s.pitches[row];
    const y = yOfRow(row);
    // With a scale, the row shading follows the scale instead of the
    // black keys: rows in key are lit and tinted sky like the keyboard's
    // in-key bars, the root's stronger; rows out of key are dark.
    const lit = mask !== null ? inScale(mask, p) : !isBlackKey(p);
    ctx.fillStyle = lit ? tokenColor(mask !== null ? "neutral-700" : "neutral-800", 0.5) : tokenColor("neutral-950");
    ctx.fillRect(KEYS_W, y, W - KEYS_W, rp);
    if (mask !== null && lit) {
      ctx.fillStyle = tokenColor("sky-400", p % 12 === s.view.scaleRoot ? 0.2 : 0.08);
      ctx.fillRect(KEYS_W, y, W - KEYS_W, rp);
    }
    if (hover?.pitch === p && hover.region === "grid") {
      ctx.fillStyle = tokenColor("neutral-700", 0.35);
      ctx.fillRect(KEYS_W, y, W - KEYS_W, rp);
    }
    ctx.fillStyle = tokenColor("neutral-950", 0.5);
    ctx.fillRect(KEYS_W, y + rp - 1, W - KEYS_W, 1);
    if (isC(p)) {
      ctx.fillStyle = tokenColor("sky-400", 0.35);
      ctx.fillRect(KEYS_W, y + rp - 1, W - KEYS_W, 1);
    }
  }

  // Grid lines: steps when they are far enough apart, beats, then bars.
  const firstBeat = Math.max(0, Math.floor(sl / ppb));
  const lastBeat = Math.min(s.timelineBeats, Math.ceil((sl + W) / ppb));
  const stepPx = s.stepBeats * ppb;
  if (stepPx >= 5) {
    ctx.fillStyle = tokenColor("neutral-800", 0.85);
    const firstStep = Math.floor(firstBeat / s.stepBeats);
    const lastStep = Math.ceil(lastBeat / s.stepBeats);
    for (let i = firstStep; i <= lastStep; i++) ctx.fillRect(Math.round(xOf(i * s.stepBeats)), RULER_H, 1, H);
  }
  if (ppb >= 6) {
    ctx.fillStyle = tokenColor("neutral-700");
    for (let b = firstBeat; b <= lastBeat; b++) ctx.fillRect(Math.round(xOf(b)), RULER_H, 1, H);
  }
  ctx.fillStyle = tokenColor("neutral-500", 0.85);
  for (const b of s.barStarts) {
    const x = xOf(b);
    if (x < KEYS_W - 1 || x > W) continue;
    ctx.fillRect(Math.round(x), RULER_H, 1, H);
  }

  // Past the end: hatched.
  if (endX < W) {
    paintHatch(ctx, Math.max(KEYS_W, endX), RULER_H, W - Math.max(KEYS_W, endX), H, xOf(0));
    ctx.fillStyle = tokenColor("neutral-400");
    ctx.fillRect(Math.round(endX), RULER_H, 1, H);
  }

  // The paste cursor. With step input on it is the step cursor: amber,
  // with the step it fills shaded.
  const cx = xOf(s.cursorBeat);
  if (s.view.step) {
    ctx.fillStyle = tokenColor("amber-500", 0.1);
    ctx.fillRect(cx, RULER_H, s.stepBeats * ppb, H);
  }
  if (cx >= KEYS_W && cx <= W) {
    ctx.fillStyle = s.view.step ? tokenColor("amber-400", 0.85) : tokenColor("neutral-300", 0.35);
    ctx.fillRect(Math.round(cx), RULER_H, s.view.step ? 2 : 1, H);
  }

  // Ghost notes: another Piano Roll, outlined, never hit tested.
  if (s.ghostNotes.length > 0) {
    ctx.strokeStyle = tokenColor("neutral-300", 0.5);
    ctx.fillStyle = tokenColor("neutral-300", 0.1);
    ctx.lineWidth = 1;
    for (const n of s.ghostNotes) {
      const row = s.rowOf.get(n.pitch);
      if (row === undefined || row < firstRow || row > lastRow) continue;
      const x = xOf(n.startBeat);
      const w = Math.max(3, n.lengthBeats * ppb - 1);
      if (x > W || x + w < KEYS_W) continue;
      const y = yOfRow(row) + 1;
      const h = Math.max(2, rp - 2);
      ctx.fillRect(x, y, w, h);
      ctx.strokeRect(Math.round(x) + 0.5, Math.round(y) + 0.5, Math.max(1, Math.round(w) - 1), Math.max(1, Math.round(h) - 1));
    }
  }

  // A pattern-length drag in progress.
  if (act?.kind === "length") {
    const lx = Math.round(xOf(act.beats));
    ctx.fillStyle = tokenColor("amber-400", 0.85);
    ctx.fillRect(lx, RULER_H, 2, H);
  }

  // Notes, unselected first so a selection sits on top.
  const list = shownNotes(s, act);
  const sel = shownSelection(s, act);
  const sweeping = act?.kind === "sweep" ? act.ids : null;
  const creating = act?.kind === "create" ? new Set(act.notes.map((n) => n.id)) : null;
  const firstVisible = sl / ppb;
  const lastVisible = (sl + W) / ppb;
  ctx.font = `600 ${Math.round(Math.min(11, Math.max(9, rp - 4)))}px ${getComputedStyle(document.documentElement).getPropertyValue("--loom-font-mono") || "monospace"}`;
  ctx.textBaseline = "middle";
  for (let pass = 0; pass < 2; pass++) {
    for (const n of list) {
      const id = n.id ?? 0;
      const selected = sel.has(id);
      if (selected !== (pass === 1)) continue;
      if (noteEnd(n) < firstVisible || n.startBeat > lastVisible) continue;
      const row = s.rowOf.get(n.pitch);
      if (row === undefined || row < firstRow || row > lastRow) continue;
      const x = xOf(n.startBeat);
      const w = Math.max(3, n.lengthBeats * ppb - 1);
      const y = yOfRow(row) + 1;
      const h = Math.max(2, rp - 2);
      const removing = sweeping?.has(id) ?? false;
      const hovered = hover?.noteId === id;
      // Flat fill, no edge or outline; hover and a note being drawn lighten it.
      const lifted = hovered || (creating?.has(id) ?? false);
      const base = removing ? "red-500" : selected ? (lifted ? "accent-300" : "accent-400") : lifted ? "amber-400" : "amber-500";
      ctx.fillStyle = tokenColor(base, 0.45 + 0.55 * n.velocity);
      ctx.fillRect(x, y, w, h);
      if (w > 26 && rp >= 11) {
        ctx.fillStyle = tokenColor("neutral-950", 0.85);
        ctx.save();
        ctx.beginPath();
        ctx.rect(x, y, w - 2, h);
        ctx.clip();
        ctx.fillText(pitchName(n.pitch), x + 3, y + h / 2 + 0.5);
        ctx.restore();
      }
    }
  }

  // Box select.
  if (act?.kind === "box") {
    const x0 = KEYS_W + Math.min(act.x0, act.x1) - sl;
    const y0 = RULER_H + Math.min(act.y0, act.y1) - st;
    const bw = Math.abs(act.x1 - act.x0);
    const bh = Math.abs(act.y1 - act.y0);
    ctx.fillStyle = tokenColor("accent-400", 0.1);
    ctx.fillRect(x0, y0, bw, bh);
    ctx.strokeStyle = tokenColor("accent-300", 0.85);
    ctx.lineWidth = 1;
    ctx.strokeRect(Math.round(x0) + 0.5, Math.round(y0) + 0.5, Math.round(bw), Math.round(bh));
  }
  ctx.restore();

  paintKeys(ctx, s, firstRow, lastRow, yOfRow, H, hover);
  paintRuler(ctx, s, xOf, W);
}

function paintKeys(
  ctx: CanvasRenderingContext2D,
  s: PaintState,
  firstRow: number,
  lastRow: number,
  yOfRow: (row: number) => number,
  H: number,
  hover: { noteId: number | null; pitch: number | null; region: string } | null
): void {
  ctx.save();
  ctx.beginPath();
  ctx.rect(0, RULER_H, KEYS_W, H - RULER_H);
  ctx.clip();
  ctx.fillStyle = tokenColor("neutral-300");
  ctx.fillRect(0, RULER_H, KEYS_W, H - RULER_H);
  const rp = s.rowPx;
  ctx.font = `${Math.round(Math.min(10, Math.max(9, rp - 3)))}px ${getComputedStyle(document.documentElement).getPropertyValue("--loom-font-mono") || "monospace"}`;
  ctx.textBaseline = "middle";
  ctx.textAlign = "right";
  for (let row = firstRow; row <= lastRow; row++) {
    const p = s.pitches[row];
    const y = yOfRow(row);
    const hot = hover?.pitch === p;
    if (isBlackKey(p)) {
      ctx.fillStyle = tokenColor(hot ? "amber-500" : "neutral-900");
      ctx.fillRect(0, y, KEYS_W * 0.62, rp);
    } else {
      if (hot) {
        ctx.fillStyle = tokenColor("amber-300");
        ctx.fillRect(0, y, KEYS_W, rp);
      }
      // A line between white keys that sit next to each other: B|C and E|F.
      const pc = p % 12;
      if (pc === 0 || pc === 5) {
        ctx.fillStyle = tokenColor("neutral-500");
        ctx.fillRect(0, y + rp - 1, KEYS_W, 1);
      }
    }
    // With a scale: keys in key carry a sky bar on the right edge, the
    // root's brighter; keys out of key grey out. The root is named in
    // every octave.
    const mask = scaleMask(s.view);
    const keyed = mask !== null && inScale(mask, p);
    const isRoot = mask !== null && p % 12 === s.view.scaleRoot;
    if (mask !== null && !keyed) {
      ctx.fillStyle = tokenColor("neutral-600", 0.5);
      ctx.fillRect(0, y, isBlackKey(p) ? KEYS_W * 0.62 : KEYS_W, rp);
    }
    if (keyed) {
      ctx.fillStyle = tokenColor("sky-400", isRoot ? 1 : 0.6);
      ctx.fillRect(KEYS_W - SCALE_BAR_W - 1, y + 1, SCALE_BAR_W, Math.max(1, rp - 2));
    }
    if ((isC(p) || isRoot) && rp >= 8) {
      ctx.fillStyle = tokenColor(isRoot ? "sky-700" : "neutral-800");
      ctx.fillText(pitchName(p), KEYS_W - (mask !== null ? SCALE_BAR_W + 4 : 4), y + rp / 2 + 0.5);
    }
  }
  ctx.fillStyle = tokenColor("neutral-700");
  ctx.fillRect(KEYS_W - 1, RULER_H, 1, H - RULER_H);
  ctx.restore();
}

function paintRuler(ctx: CanvasRenderingContext2D, s: PaintState, xOf: (beat: number) => number, W: number): void {
  ctx.fillStyle = tokenColor("neutral-900");
  ctx.fillRect(0, 0, W, RULER_H);
  ctx.save();
  ctx.beginPath();
  ctx.rect(KEYS_W, 0, W - KEYS_W, RULER_H);
  ctx.clip();
  const ppb = s.pxPerBeat;
  if (ppb >= 8) {
    ctx.fillStyle = tokenColor("neutral-700");
    for (let b = 0; b <= s.timelineBeats; b++) {
      const x = xOf(b);
      if (x < KEYS_W - 1 || x > W) continue;
      ctx.fillRect(Math.round(x), RULER_H - 5, 1, 5);
    }
  }
  ctx.font = `${tokenPx("font-size-sm") || 10}px ${getComputedStyle(document.documentElement).getPropertyValue("--loom-font-mono") || "monospace"}`;
  ctx.textBaseline = "middle";
  ctx.textAlign = "left";
  // Bar numbers, thinned out so labels never overlap.
  let lastLabelX = -Infinity;
  s.barStarts.forEach((b, i) => {
    const x = xOf(b);
    if (x > W) return;
    ctx.fillStyle = tokenColor("neutral-600");
    ctx.fillRect(Math.round(x), 0, 1, RULER_H);
    if (x - lastLabelX >= 28) {
      ctx.fillStyle = tokenColor("neutral-400");
      ctx.fillText(String(i + 1), x + 4, RULER_H / 2);
      lastLabelX = x;
    }
  });
  const endX = xOf(s.timelineBeats);
  if (endX < W) paintHatch(ctx, endX, 0, W - endX, RULER_H - 1, xOf(0));
  // The pattern-end handle: a tab on the ruler at the loop point.
  if (!s.inArrangement) {
    const ex = Math.round(xOf(s.timelineBeats));
    ctx.fillStyle = tokenColor("amber-400");
    ctx.fillRect(ex - 3, 3, 6, RULER_H - 6);
    ctx.fillStyle = tokenColor("neutral-950", 0.5);
    ctx.fillRect(ex - 1, 6, 1, RULER_H - 12);
    ctx.fillRect(ex + 1, 6, 1, RULER_H - 12);
  }

  // The paste cursor: a small flag.
  const cx = Math.round(xOf(s.cursorBeat));
  ctx.fillStyle = tokenColor("neutral-200");
  ctx.beginPath();
  ctx.moveTo(cx - 4, RULER_H - 6);
  ctx.lineTo(cx + 4, RULER_H - 6);
  ctx.lineTo(cx, RULER_H);
  ctx.closePath();
  ctx.fill();
  ctx.restore();
  ctx.fillStyle = tokenColor("neutral-800");
  ctx.fillRect(0, RULER_H - 1, W, 1);
}

// The ground every lane shares: beat lines, the pattern's end, the gutter.
// Past the pattern end: the hatch the Arrangement draws past the song end
// and the Sequencer editor past its last step (panels.css). Anchored to
// beat 0 so it scrolls with the grid.
function paintHatch(ctx: CanvasRenderingContext2D, x: number, y: number, w: number, h: number, originX: number): void {
  if (w <= 0 || h <= 0) return;
  const period = 10;
  ctx.save();
  ctx.beginPath();
  ctx.rect(x, y, w, h);
  ctx.clip();
  ctx.fillStyle = tokenColor("neutral-950");
  ctx.fillRect(x, y, w, h);
  ctx.strokeStyle = tokenColor("neutral-800", 0.5);
  ctx.lineWidth = 1;
  ctx.beginPath();
  const from = x - h - ((((x - h - originX) % period) + period) % period);
  for (let a = from; a < x + w; a += period) {
    ctx.moveTo(a, y + h);
    ctx.lineTo(a + h, y);
  }
  ctx.stroke();
  ctx.restore();
}

function paintLaneGround(ctx: CanvasRenderingContext2D, s: PaintState, sl: number, W: number, H: number): (beat: number) => number {
  const ppb = s.pxPerBeat;
  const xOf = (beat: number) => KEYS_W + beat * ppb - sl;
  ctx.fillStyle = tokenColor("neutral-950");
  ctx.fillRect(0, 0, W, H);
  if (ppb >= 8) {
    ctx.fillStyle = tokenColor("neutral-800", 0.5);
    const first = Math.max(0, Math.floor(sl / ppb));
    const last = Math.min(s.timelineBeats, Math.ceil((sl + W) / ppb));
    for (let b = first; b <= last; b++) ctx.fillRect(Math.round(xOf(b)), 0, 1, H);
  }
  ctx.fillStyle = tokenColor("neutral-700", 0.85);
  for (const b of s.barStarts) {
    const x = xOf(b);
    if (x >= KEYS_W && x <= W) ctx.fillRect(Math.round(x), 0, 1, H);
  }
  const endX = xOf(s.timelineBeats);
  if (endX < W) paintHatch(ctx, Math.max(KEYS_W, endX), 0, W - Math.max(KEYS_W, endX), H, xOf(0));
  return xOf;
}

function paintLaneFrame(ctx: CanvasRenderingContext2D, W: number, H: number): void {
  ctx.fillStyle = tokenColor("neutral-900");
  ctx.fillRect(0, 0, KEYS_W, H);
  ctx.fillStyle = tokenColor("neutral-800");
  ctx.fillRect(0, 0, W, 1);
  ctx.fillRect(KEYS_W - 1, 0, 1, H);
}

// Velocity or Chance: one stem per note at its start.
function paintNoteLane(canvas: HTMLCanvasElement, sc: HTMLDivElement, s: PaintState, act: Interaction | null, lane: ShownLane): void {
  const W = canvas.clientWidth;
  const H = canvas.clientHeight;
  const ctx = fitCanvas(canvas, W, H);
  if (!ctx) return;
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  const xOf = paintLaneGround(ctx, s, sc.scrollLeft, W, H);
  const yOf = (v: number) => LANE_PAD + (1 - v) * (H - 2 * LANE_PAD);
  ctx.fillStyle = tokenColor("neutral-800", 0.85);
  for (const v of [0.25, 0.5, 0.75]) ctx.fillRect(KEYS_W, Math.round(yOf(v)), W - KEYS_W, 1);

  ctx.save();
  ctx.beginPath();
  ctx.rect(KEYS_W, 0, W - KEYS_W, H);
  ctx.clip();
  const chance = lane.kind === "chance";
  const list = shownNotes(s, act);
  const sel = shownSelection(s, act);
  for (let pass = 0; pass < 2; pass++) {
    for (const n of list) {
      const selected = sel.has(n.id ?? 0);
      if (selected !== (pass === 1)) continue;
      const x = Math.round(xOf(n.startBeat));
      if (x < KEYS_W - 4 || x > W + 4) continue;
      const top = Math.round(yOf(chance ? (n.chance ?? 1) : n.velocity));
      ctx.fillStyle = tokenColor(selected ? "accent-400" : laneColor(lane.kind));
      ctx.fillRect(x, top, 1, H - top);
      ctx.fillRect(x - 2, top - 1, Math.max(5, Math.min(n.lengthBeats * s.pxPerBeat - 1, 14)), 3);
    }
  }
  if (act?.kind === "velocity" && act.line?.key === lane.key) {
    ctx.strokeStyle = tokenColor("neutral-200", 0.85);
    ctx.lineWidth = 1;
    ctx.setLineDash([4, 3]);
    ctx.beginPath();
    ctx.moveTo(xOf(act.line.b0), yOf(act.line.v0));
    ctx.lineTo(xOf(act.line.b1), yOf(act.line.v1));
    ctx.stroke();
    ctx.setLineDash([]);
  }
  ctx.restore();
  paintLaneFrame(ctx, W, H);
}

// CC, pitch bend or mod: the curve, its fill and its points.
function paintCurveLane(canvas: HTMLCanvasElement, sc: HTMLDivElement, s: PaintState, act: Interaction | null, lane: ShownLane): void {
  const W = canvas.clientWidth;
  const H = canvas.clientHeight;
  const ctx = fitCanvas(canvas, W, H);
  if (!ctx) return;
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  const xOf = paintLaneGround(ctx, s, sc.scrollLeft, W, H);
  const yOf = (v: number) => LANE_PAD + (1 - v) * (H - 2 * LANE_PAD);
  const color = laneColor(lane.kind);
  ctx.fillStyle = tokenColor("neutral-800", 0.85);
  ctx.fillRect(KEYS_W, Math.round(yOf(0.5)), W - KEYS_W, 1);

  const points = act?.kind === "lane" && act.key === lane.key ? act.points : (lane.data?.points ?? []);
  ctx.save();
  ctx.beginPath();
  ctx.rect(KEYS_W, 0, W - KEYS_W, H);
  ctx.clip();
  if (points.length > 0) {
    const x0 = Math.max(KEYS_W, xOf(0));
    const x1 = Math.min(W, xOf(s.timelineBeats));
    ctx.beginPath();
    for (let x = x0; x <= x1; x += 2) {
      const y = yOf(curveValueAt(points, (x - KEYS_W + sc.scrollLeft) / s.pxPerBeat));
      if (x === x0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.strokeStyle = tokenColor(color);
    ctx.lineWidth = 1.5;
    ctx.stroke();
    ctx.lineTo(x1, H);
    ctx.lineTo(x0, H);
    ctx.closePath();
    ctx.fillStyle = tokenColor(color, 0.1);
    ctx.fill();
    ctx.fillStyle = tokenColor(color);
    for (const p of points) {
      const x = xOf(p.beat);
      if (x < KEYS_W - 4 || x > W + 4) continue;
      ctx.fillRect(Math.round(x) - 2, Math.round(yOf(p.value)) - 2, 5, 5);
    }
  } else {
    ctx.fillStyle = tokenColor("neutral-500");
    ctx.font = `${tokenPx("font-size-sm") || 10}px ${getComputedStyle(document.documentElement).getPropertyValue("--loom-font-mono") || "monospace"}`;
    ctx.textBaseline = "middle";
    ctx.textAlign = "left";
    ctx.fillText("Empty. Click to add a point, drag to paint", KEYS_W + 8, H / 2);
  }
  ctx.restore();
  paintLaneFrame(ctx, W, H);
}