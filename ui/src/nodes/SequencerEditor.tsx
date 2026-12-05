/**
 * Sequencer docked editor: every row and step at once.
 * Bars follow the dock chip grammar, like Piano Roll.
 *
 * Selection is a local step range; none means all.
 * Randomize, Reverse and Invert act on the target row.
 * Shift moves whole steps, every row together.
 * Value rows move among active steps. See sequencerEdit.ts.
 * The clipboard is shared across Sequencers per session.
 *
 * Every edit is one setSequencerSteps undo step.
 */
import {
  useCallback,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  type WheelEvent as ReactWheelEvent,
} from "react";
import { useGraphStore, type LoomNode } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { chipButtonClass } from "@/lib/buttonStyles";
import { usePointerDrag } from "@/lib/drag/trackPointerDrag";
import { useLiveEffect, useLiveValue } from "@/live/useLive";
import { liveStore } from "@/live/liveStore";
import { useShallow } from "zustand/react/shallow";
import { meterSegments, type MeterSegment } from "@/arrangement/arrangementMath";
import { DockHeader } from "@/dock/dockSlots";
import {
  DOCK_COMPACT_PX,
  DockChoiceList,
  DockField,
  DockMenu,
  DockMenuItem,
  DockPopAction,
  DockPopRow,
  DockPopSection,
  DockRootGrid,
  DockScope,
  DockSegmented,
  useElementWidth,
} from "@/dock/DockControls";
import { PianoRollPlayhead } from "@/nodes/pianoRollShared";
import { NOTE_DIVISION_LABELS } from "@/lib/length/lengthUnits";
import {
  ONE_SHOT_PARAM_ID,
  RATE_PARAM_ID,
  DIRECTION_PARAM_ID,
  DIRECTION_FORWARD,
  DIRECTION_LABELS,
  KEY_PARAM_ID,
  OCTAVE_PARAM_ID,
  SCALE_PARAM_ID,
  PITCH_MOD_PARAM_ID,
  SWING_PARAM_ID,
  VELOCITY_MOD_PARAM_ID,
  DECAY_MOD_PARAM_ID,
  CHANCE_MOD_PARAM_ID,
  SEED_PARAM_ID,
  DIRECTION_RANDOM,
  chanceOf,
  playedStepOffset,
  scaleIntervalsForChoice,
  KEY_NAMES,
  MIN_OCTAVE,
  MAX_OCTAVE,
  MIN_STEPS,
  MAX_STEPS,
  SCALE_CHOICE_LABELS,
  octaveLabel,
  clamp,
  findStep,
  numStepsFromPatternLength,
  patternLengthFromNumSteps,
  stepLengthBeatsForRateIndex,
  DEFAULT_STEP_COUNT,
  DEFAULT_RATE_DIVISION_INDEX,
} from "@/nodes/sequencerShared";
import {
  ALL_ROWS,
  ROW_LABELS,
  ROW_SPECS,
  VALUE_ROWS,
  clearRange,
  copyRange,
  duplicateRange,
  euclidGates,
  invertRow,
  normalizeRange,
  pasteClip,
  randomizeGates,
  randomizeRow,
  reverseRow,
  shiftRow,
  fractionOf,
  viewRangeFor,
  type SequencerRow,
  type StepRange,
  type ValueRow,
} from "@/nodes/sequencerEdit";
import { useSequencerView } from "@/nodes/sequencerView";
import { SequencerStepCell } from "@/nodes/SequencerStepCell";
import { SequencerStepMenu } from "@/nodes/SequencerStepMenu";
import { seamNear, useStepGestures, type StepGeometry } from "@/nodes/useStepGestures";
import { KnobValueText } from "@/lib/knob/Knob";
import { ParamKnob } from "@/nodes/DeviceNode";
import type { MidiNoteDescriptor } from "@/types";

// Cell width bounds; Fit picks within them.
const MIN_CELL_W = 14;
const MAX_CELL_W = 96;
const DEFAULT_CELL_W = 26;
// Right of the grid, for the row knobs.
const TAIL_W = 92;
// Each row ends in the knob that offsets it.
const TAIL_PARAM_IDS: Partial<Record<SequencerRow, number>> = {
  gate: SWING_PARAM_ID,
  velocity: VELOCITY_MOD_PARAM_ID,
  decay: DECAY_MOD_PARAM_ID,
  pitch: PITCH_MOD_PARAM_ID,
  chance: CHANCE_MOD_PARAM_ID,
};
const SEED_MIN = 0;
const SEED_MAX = 9999;
// Matches Piano Roll's keyboard column.
const LABEL_W = 52;
const RULER_H = 20;
const GATE_ROW_H = 32;
// Value rows share height; below minimum, frame scrolls.
const VALUE_ROW_MIN_H = 32;
const VALUE_ROW_MAX_H = 120;
const VALUE_ROW_DEFAULT_H = 48;
const DEFAULT_DENSITY = 50;
const DEFAULT_EUCLID_HITS = 5;
// A beat label needs this much room.
const MIN_BEAT_LABEL_PX = 28;

/**
 * The meter at the transport.
 * Re-renders only when that meter changes, never per frame.
 */
function useMeterAtTransport(): MeterSegment {
  const meter = useGraphStore(
    useShallow((s) => ({ beatsPerBar: s.arrangement.beatsPerBar, beatUnit: s.arrangement.beatUnit, meterChanges: s.arrangement.meterChanges }))
  );
  const segments = useMemo(() => meterSegments(meter), [meter]);
  const segmentAt = (ppq: number) => Math.max(0, segments.findIndex((seg) => ppq >= seg.start - 1e-6 && ppq < seg.end - 1e-6));
  const [index, setIndex] = useState(() => segmentAt(liveStore.get("transport", "ppqPosition") ?? 0));
  const indexRef = useRef(index);
  useEffect(() => {
    const next = segmentAt(liveStore.get("transport", "ppqPosition") ?? 0);
    indexRef.current = next;
    setIndex(next);
  }, [segments]);
  useLiveEffect("transport", "ppqPosition", (ppq) => {
    const next = segmentAt(ppq ?? 0);
    if (next !== indexRef.current) {
      indexRef.current = next;
      setIndex(next);
    }
  });
  return segments[index] ?? segments[0];
}

// Fits the 52px label column.
const SHORT_LABELS: Record<SequencerRow, string> = {
  gate: "Gate",
  velocity: "Vel",
  decay: "Decay",
  pitch: "Pitch",
  chance: "Chance",
  ratchet: "Ratch",
  condition: "Cond",
};

type MinMax = Record<ValueRow, { min: number; max: number }>;

// Full range, except Decay and Pitch.
function defaultMinMax(): MinMax {
  const out = Object.fromEntries(VALUE_ROWS.map((row) => [row, { min: ROW_SPECS[row].min, max: ROW_SPECS[row].max }])) as MinMax;
  out.decay = { min: ROW_SPECS.decay.min, max: 100 };
  out.pitch = { min: -12, max: 12 };
  return out;
}

function fitValueRowHeight(frameHeight: number): number {
  if (frameHeight <= 0) return VALUE_ROW_DEFAULT_H;
  const share = Math.floor((frameHeight - RULER_H - GATE_ROW_H) / VALUE_ROWS.length);
  return clamp(share, VALUE_ROW_MIN_H, VALUE_ROW_MAX_H);
}

// Wheel scrolls sideways once vertical scroll is exhausted.
function scrollSideways(e: ReactWheelEvent<HTMLDivElement>) {
  const el = e.currentTarget;
  if (e.deltaX !== 0 || e.shiftKey) return;
  if (el.scrollHeight > el.clientHeight || el.scrollWidth <= el.clientWidth) return;
  el.scrollLeft += e.deltaY;
}

// Bounded integer from a DockField.
function intCommit(min: number, max: number, onCommit: (v: number) => void) {
  return (text: string) => {
    const parsed = Number(text.replace("%", ""));
    if (Number.isFinite(parsed)) onCommit(clamp(Math.round(parsed), min, max));
  };
}

const rowColor = (row: SequencerRow) => `oklch(var(--loom-seq-${row}))`;

export function SequencerEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  return node ? <SequencerEditorBody nodeId={nodeId} node={node} /> : null;
}

function SequencerEditorBody({ nodeId, node }: { nodeId: number; node: LoomNode }) {
  const setSequencerSteps = useGraphStore((s) => s.setSequencerSteps);
  const setSequencerRate = useGraphStore((s) => s.setSequencerRate);
  const anchorPpq = useLiveValue("sequencerAnchors", nodeId, 0);
  const clip = useSequencerView((s) => s.clip);
  const setClip = useSequencerView((s) => s.setClip);

  const [targetRow, setTargetRow] = useState<SequencerRow>("velocity");
  const [selection, setSelection] = useState<StepRange | null>(null);
  const [minMax, setMinMax] = useState<MinMax>(defaultMinMax);
  const [density, setDensity] = useState(DEFAULT_DENSITY);
  const [euclidHits, setEuclidHits] = useState(DEFAULT_EUCLID_HITS);
  const [euclidRotation, setEuclidRotation] = useState(0);
  const [generateOpen, setGenerateOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const rootW = useElementWidth(rootRef);
  const compact = rootW > 0 && rootW < DOCK_COMPACT_PX;

  const pointerDrag = usePointerDrag();
  const stripRefs = useRef<Partial<Record<SequencerRow, HTMLDivElement | null>>>({});

  // Value rows fill the panel height, cells its width.
  const [frameSize, setFrameSize] = useState({ w: 0, h: 0 });
  const [frameEl, setFrameEl] = useState<HTMLDivElement | null>(null);
  const observerRef = useRef<ResizeObserver | null>(null);
  const frameRef = useCallback((el: HTMLDivElement | null) => {
    observerRef.current?.disconnect();
    observerRef.current = null;
    setFrameEl(el);
    if (!el) return;
    const observer = new ResizeObserver(() => setFrameSize({ w: el.clientWidth, h: el.clientHeight }));
    observer.observe(el);
    observerRef.current = observer;
  }, []);
  const meter = useMeterAtTransport();
  const barBeats = meter.beats;
  const zoomCellW = useSequencerView((s) => s.cellW[nodeId]);
  const setCellW = useSequencerView((s) => s.setCellW);
  const zoomRef = useRef({ cellW: MIN_CELL_W });
  const pendingScroll = useRef<number | null>(null);

  // Ctrl+wheel zooms time around the pointer, as Piano Roll.
  useEffect(() => {
    if (!frameEl) return;
    const el = frameEl;
    function onWheel(e: WheelEvent) {
      if (!(e.ctrlKey || e.metaKey)) return;
      e.preventDefault();
      e.stopPropagation();
      const cur = zoomRef.current.cellW;
      const px = Math.max(0, e.clientX - el.getBoundingClientRect().left - LABEL_W);
      const pos = (px + el.scrollLeft) / cur;
      const next = clamp(Math.round(cur * Math.exp(-e.deltaY * 0.0015)), MIN_CELL_W, MAX_CELL_W);
      if (next === cur) return;
      pendingScroll.current = Math.max(0, pos * next - px);
      setCellW(nodeId, next);
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => el.removeEventListener("wheel", onWheel);
  }, [frameEl, nodeId, setCellW]);

  useLayoutEffect(() => {
    if (pendingScroll.current === null || !frameEl) return;
    frameEl.scrollLeft = pendingScroll.current;
    pendingScroll.current = null;
  });

  const data = node.data;
  const notes = data.notes ?? [];
  const paramValue = (id: number, fallback: number) => data.params.find((p) => p.id === id)?.value ?? fallback;
  const rateIndex = Math.round(paramValue(RATE_PARAM_ID, DEFAULT_RATE_DIVISION_INDEX));
  const isOneShot = paramValue(ONE_SHOT_PARAM_ID, 0) >= 0.5;
  const direction = Math.round(paramValue(DIRECTION_PARAM_ID, DIRECTION_FORWARD));
  const keyRoot = Math.round(paramValue(KEY_PARAM_ID, 0));
  const octave = Math.round(paramValue(OCTAVE_PARAM_ID, 0));
  const scaleChoice = Math.round(paramValue(SCALE_PARAM_ID, 0));
  const scaleIntervals = scaleIntervalsForChoice(scaleChoice);
  const pitchMod = paramValue(PITCH_MOD_PARAM_ID, 0);
  const seed = Math.round(paramValue(SEED_PARAM_ID, 0));
  const seedUsed =
    direction === DIRECTION_RANDOM || paramValue(CHANCE_MOD_PARAM_ID, 0) < 0 || notes.some((n) => chanceOf(n) < 1);
  const tailParam = (row: SequencerRow) => data.params.find((p) => p.id === TAIL_PARAM_IDS[row]);
  // Non-Forward playhead follows the reported step.
  const forward = direction === DIRECTION_FORWARD;
  const stepLengthBeats = stepLengthBeatsForRateIndex(rateIndex);
  const patternLengthBeats = data.patternLengthBeats ?? patternLengthFromNumSteps(DEFAULT_STEP_COUNT, stepLengthBeats);
  const numSteps = numStepsFromPatternLength(patternLengthBeats, stepLengthBeats);
  const range: StepRange = selection ? normalizeRange(selection, numSteps) : { from: 0, to: numSteps - 1 };
  const rangeLength = range.to - range.from + 1;
  const fitting = zoomCellW === undefined;
  const fitCellW = frameSize.w > 0 ? clamp(Math.floor((frameSize.w - LABEL_W - TAIL_W) / numSteps), MIN_CELL_W, MAX_CELL_W) : DEFAULT_CELL_W;
  const cellW = zoomCellW ?? fitCellW;
  zoomRef.current.cellW = cellW;
  const valueRowHeight = fitValueRowHeight(frameSize.h);
  const rowHeight = (row: SequencerRow) => (row === "gate" ? GATE_ROW_H : valueRowHeight);
  const gridHeight = RULER_H + ALL_ROWS.reduce((h, r) => h + rowHeight(r), 0);
  const rowTop = (row: SequencerRow) => RULER_H + ALL_ROWS.slice(0, ALL_ROWS.indexOf(row)).reduce((h, r) => h + rowHeight(r), 0);

  const commit = (next: MidiNoteDescriptor[]) => void setSequencerSteps(nodeId, next, patternLengthBeats);

  const activeInRange = notes.filter((n) => {
    const step = Math.round(n.startBeat / stepLengthBeats);
    return step >= range.from && step <= range.to;
  }).length;

  const canRandomize = targetRow === "gate" || activeInRange > 0;
  const canShift = activeInRange > 0 && range.to > range.from;
  const canReverse = targetRow === "gate" ? canShift : activeInRange > 1;
  const canInvert = targetRow === "gate" || activeInRange > 0;
  const canDuplicate = selection !== null && activeInRange > 0 && range.to < numSteps - 1;
  const hits = clamp(euclidHits, 0, rangeLength);
  const rotation = clamp(euclidRotation, 0, Math.max(0, rangeLength - 1));

  function changePatternLength(count: number) {
    const steps = clamp(count, MIN_STEPS, MAX_STEPS);
    const newLength = patternLengthFromNumSteps(steps, stepLengthBeats);
    void setSequencerSteps(nodeId, notes.filter((n) => n.startBeat < newLength - 1e-9), newLength);
  }

  function randomize() {
    if (targetRow === "gate") {
      commit(randomizeGates(notes, range, density, stepLengthBeats));
    } else {
      const { min, max } = minMax[targetRow];
      commit(randomizeRow(notes, targetRow, range, min, max, stepLengthBeats));
    }
  }

  // Gate shift carries each note's fields.
  function shift(delta: number) {
    commit(shiftRow(notes, "gate", range, delta, stepLengthBeats));
  }

  function copy() {
    setClip(copyRange(notes, range, stepLengthBeats));
  }

  function paste() {
    if (clip) commit(pasteClip(notes, clip, range.from, numSteps, stepLengthBeats));
  }

  // Selection moves onto the copy.
  function duplicate() {
    if (!canDuplicate) return;
    const result = duplicateRange(notes, range, numSteps, stepLengthBeats);
    if (!result) return;
    commit(result.notes);
    setSelection(result.copied);
  }

  function clear() {
    if (activeInRange > 0) commit(clearRange(notes, range, stepLengthBeats));
  }

  // Keeps the length, clamped at both ends.
  function moveSelection(delta: number) {
    if (!selection) {
      setSelection({ from: 0, to: 0 });
      return;
    }
    const d = clamp(delta, -range.from, numSteps - 1 - range.to);
    setSelection({ from: selection.from + d, to: selection.to + d });
  }

  function resizeSelection(delta: number) {
    if (!selection) {
      setSelection({ from: 0, to: 0 });
      return;
    }
    setSelection({ from: selection.from, to: clamp(selection.to + delta, 0, numSteps - 1) });
  }

  function moveTargetRow(delta: number) {
    const i = ALL_ROWS.indexOf(targetRow);
    setTargetRow(ALL_ROWS[clamp(i + delta, 0, ALL_ROWS.length - 1)]);
  }

  // Handled keys stop here, or canvas acts too.
  // Del with nothing selected is swallowed, never clears all.
  function handleKeyDown(e: ReactKeyboardEvent<HTMLDivElement>) {
    if (e.target instanceof HTMLInputElement || e.target instanceof HTMLTextAreaElement) return;
    const ctrl = e.ctrlKey || e.metaKey;
    const key = e.key.toLowerCase();
    const arrow = e.key === "ArrowLeft" ? -1 : e.key === "ArrowRight" ? 1 : 0;
    let handled = true;
    if (ctrl && key === "c") copy();
    else if (ctrl && key === "v") paste();
    else if (ctrl && key === "d") duplicate();
    else if (ctrl && key === "a") setSelection(null);
    else if (!ctrl && (e.key === "Delete" || e.key === "Backspace")) {
      if (selection) clear();
    } else if (e.key === "Escape" && selection) setSelection(null);
    else if (!ctrl && arrow !== 0) {
      if (e.altKey) {
        if (canShift) shift(arrow);
      } else if (e.shiftKey) resizeSelection(arrow);
      else moveSelection(arrow);
    } else if (!ctrl && (e.key === "ArrowUp" || e.key === "ArrowDown")) moveTargetRow(e.key === "ArrowUp" ? -1 : 1);
    else handled = false;
    if (handled) {
      e.preventDefault();
      e.stopPropagation();
    }
  }

  // preventDefault blocks click focus, so focus by hand.
  const focusPanel = () => rootRef.current?.focus({ preventScroll: true });

  function setRowMinMax(row: ValueRow, field: "min" | "max", value: number) {
    setMinMax((prev) => ({ ...prev, [row]: { ...prev[row], [field]: value } }));
  }

  // Step under a pointer x.
  const stepAt = (rect: DOMRect, clientX: number) =>
    clamp(Math.floor((clientX - rect.left) / cellW), 0, numSteps - 1);

  function beginSelect(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.preventDefault();
    focusPanel();
    const rect = e.currentTarget.getBoundingClientRect();
    const anchor = stepAt(rect, e.clientX);
    setSelection({ from: anchor, to: anchor });
    pointerDrag.track({ onMove: (ev) => setSelection({ from: anchor, to: stepAt(rect, ev.clientX) }), onUp: () => {} });
  }

  // Rects are read once per gesture.
  function geometry(): StepGeometry | null {
    const gate = stripRefs.current.gate;
    if (!gate) return null;
    const left = gate.getBoundingClientRect().left;
    const rects = ALL_ROWS.map((row) => ({ row, rect: stripRefs.current[row]?.getBoundingClientRect() }));
    const rectOf = (row: SequencerRow) => rects.find((r) => r.row === row)?.rect;
    return {
      stepAt: (x) => clamp(Math.floor((x - left) / cellW), 0, numSteps - 1),
      rowAt: (y) => rects.find((r) => r.rect && y >= r.rect.top && y < r.rect.bottom)?.row ?? null,
      fractionAt: (row, y) => {
        const r = rectOf(row);
        return r && r.height > 0 ? 1 - (y - r.top) / r.height : 0;
      },
      rowHeight: (row) => rowHeight(row),
      seamAt: (x) => seamNear(x - left, cellW, 1, numSteps),
      zoom: () => 1,
    };
  }

  const gestures = useStepGestures({
    notes,
    numSteps,
    stepLengthBeats,
    geometry,
    commit,
    onPress: ({ row }) => {
      focusPanel();
      setTargetRow(row);
    },
  });
  const { wheelRef } = gestures;
  const setGridRef = useCallback((el: HTMLDivElement | null) => wheelRef(el), [wheelRef]);
  const menuStep = gestures.menuTarget?.step;
  const menuNote = menuStep === undefined ? undefined : findStep(notes, menuStep, stepLengthBeats);

  const scopeText = selection
    ? range.from === range.to
      ? `Step ${range.from + 1}`
      : `Steps ${range.from + 1}–${range.to + 1}`
    : "All steps";
  const scopeWords = selection ? "the selected steps" : "every step";

  // By beat position, so slow Rates draw bars.
  // Bars count from step 1.
  const beatOf = (step: number) => step * stepLengthBeats;
  const isWhole = (v: number) => Math.abs(v - Math.round(v)) < 1e-6;
  const barIndexOf = (step: number) => Math.floor(beatOf(step) / barBeats + 1e-6);
  const beatInBar = (step: number) => beatOf(step) - barIndexOf(step) * barBeats;
  const isBarStart = (step: number) => isWhole(beatOf(step) / barBeats);
  const isBeatStart = (step: number) => isWhole(beatInBar(step) / meter.unit);
  const showBeats = (cellW / stepLengthBeats) * meter.unit >= MIN_BEAT_LABEL_PX || patternLengthBeats <= barBeats + 1e-6;
  function tickLabel(step: number): string | null {
    if (isBarStart(step)) return String(barIndexOf(step) + 1);
    if (showBeats && isBeatStart(step)) return `${barIndexOf(step) + 1}.${Math.round(beatInBar(step) / meter.unit) + 1}`;
    return null;
  }

  function cellClass(step: number): string {
    if (isBarStart(step)) return "sequencer-editor__cell sequencer-editor__cell--bar";
    if (isBeatStart(step)) return "sequencer-editor__cell sequencer-editor__cell--beat";
    return "sequencer-editor__cell";
  }

  function renderGateCell(step: number) {
    const on = gestures.isOn(step);
    const tie = gestures.tieOf(step);
    const hint =
      tie === "bridge" ? `Step ${step + 1}: tied into ${step + 2}` : tie === "open" ? `Step ${step + 1}: tied, holds to the next step` : undefined;
    return (
      <SequencerStepCell
        key={step}
        row="gate"
        className={cellClass(step)}
        width={cellW}
        height={GATE_ROW_H}
        on={on}
        tie={tie}
        seamHint={gestures.hoverSeam === step ? `Tie into step ${step + 2}   [Click]: tie` : undefined}
        hint={hint}
      />
    );
  }

  // Pitch shows what plays, the drawn value as a ghost.
  function stepText(row: ValueRow, step: number): { value: number | null; ghost: number | null; text: string } {
    const spec = ROW_SPECS[row];
    const raw = gestures.isOn(step) ? gestures.shownValue(row, step) : null;
    if (raw === null) return { value: null, ghost: null, text: "" };
    const played = row === "pitch" ? playedStepOffset(raw, pitchMod, scaleIntervals) : raw;
    const text = played !== raw ? `${spec.format(raw)} > ${spec.format(played)}` : spec.format(raw);
    return { value: played, ghost: played !== raw ? raw : null, text };
  }

  function renderValueCell(row: ValueRow, step: number) {
    const view = viewRangeFor(row);
    const { value, ghost, text } = stepText(row, step);
    return (
      <SequencerStepCell
        key={step}
        row={row}
        className={cellClass(step)}
        width={cellW}
        height={rowHeight(row)}
        value={value}
        ghost={ghost}
        viewMin={view.min}
        viewMax={view.max}
        hint={value === null ? undefined : `Step ${step + 1}: ${text}`}
      />
    );
  }

  // Shades what Randomize cannot reach on the target row.
  // Only while Generate is open.
  function renderGuides(row: ValueRow) {
    if (!generateOpen || row !== targetRow) return null;
    const spec = ROW_SPECS[row];
    const { min, max } = minMax[row];
    if (min <= spec.min && max >= spec.max) return null;
    const view = viewRangeFor(row);
    const lo = fractionOf(min, view);
    const hi = fractionOf(max, view);
    const left = range.from * cellW;
    const width = rangeLength * cellW;
    const cls = `sequencer-editor__shade sequencer-editor__shade--${row}`;
    return (
      <>
        {lo > 0 && <div className={cls} style={{ left, width, bottom: 0, height: `${lo * 100}%` }} />}
        {hi < 1 && <div className={cls} style={{ left, width, top: 0, height: `${(1 - hi) * 100}%` }} />}
      </>
    );
  }

  function renderTail(row: SequencerRow | null) {
    const p = row ? tailParam(row) : undefined;
    return (
      <div className="sequencer-editor__tail" style={{ width: TAIL_W }}>
        {p && (
          <ParamKnob
            nodeId={nodeId}
            paramId={p.id}
            name={p.name}
            value={p.value}
            rangeStart={p.rangeStart}
            rangeEnd={p.rangeEnd}
            resetValue={p.resetValue}
            stepped={p.stepped}
            logarithmic={p.logarithmic}
            mappedControlPort={p.mappedControlPort}
            kind="sequencer"
            layout="row"
          />
        )}
      </div>
    );
  }

  const hover = gestures.hover;
  let readout = "";
  if (gestures.hoverSeam !== null) readout = `Tie into step ${gestures.hoverSeam + 2}`;
  else if (hover && hover.row !== "gate" && gestures.isOn(hover.step)) {
    readout = `Step ${hover.step + 1}  ${ROW_LABELS[hover.row]} ${stepText(hover.row, hover.step).text}`;
  } else if (hover) readout = `Step ${hover.step + 1}  ${gestures.isOn(hover.step) ? "on" : "off"}`;

  const targetName = ROW_LABELS[targetRow];
  const valueSpec = targetRow === "gate" ? null : ROW_SPECS[targetRow];
  const rateLabel = NOTE_DIVISION_LABELS[rateIndex] ?? "1/16";
  const patternValue = `${numSteps} ${numSteps === 1 ? "step" : "steps"} · ${rateLabel} · ${DIRECTION_LABELS[direction] ?? "Forward"}${isOneShot ? " · One-Shot" : ""}`;
  const scaleLabel = SCALE_CHOICE_LABELS[scaleChoice] ?? "Off";
  const keyValue = `${KEY_NAMES[keyRoot] ?? "C"}${octaveLabel(octave)}${scaleChoice > 0 ? ` ${scaleLabel}` : ""}`;

  return (
    <div ref={rootRef} tabIndex={-1} onKeyDown={handleKeyDown} className="curve-lfo-editor sequencer-editor">
      <DockHeader
        meta={readout ? <span className="sequencer-editor__readout">{readout}</span> : undefined}
        tools={
          <>
            <DockMenu label="Pattern" value={patternValue} compact={compact} hint="Length, Rate, Direction and playback. The node's own settings">
              <DockPopSection title="Length">
                <DockPopRow>
                  <DockField
                    value={String(numSteps)}
                    width="3.25rem"
                    suffix={`steps, ${MIN_STEPS} to ${MAX_STEPS}`}
                    hint="How many steps the pattern has. Steps past a shorter length are dropped"
                    onCommit={intCommit(MIN_STEPS, MAX_STEPS, changePatternLength)}
                  />
                </DockPopRow>
              </DockPopSection>
              <DockPopSection title="Rate">
                <DockSegmented
                  options={NOTE_DIVISION_LABELS.map((label, i) => ({ value: i, label }))}
                  value={rateIndex}
                  onChange={(i) => void setSequencerRate(nodeId, i)}
                  hint="The note value one step stands for. The pattern keeps its steps"
                />
              </DockPopSection>
              <DockPopSection title="Direction">
                <DockSegmented
                  options={DIRECTION_LABELS.map((label, i) => ({ value: i, label }))}
                  value={direction}
                  onChange={(i) => commitParam(nodeId, DIRECTION_PARAM_ID, i)}
                />
              </DockPopSection>
              <DockPopSection title="Playback">
                <DockSegmented
                  options={[
                    { value: 0, label: "Loop", hint: "Loop the pattern while the transport plays" },
                    { value: 1, label: "One-Shot", hint: "Play one pass per Trigger or transport start, then stop" },
                  ]}
                  value={isOneShot ? 1 : 0}
                  onChange={(v) => commitParam(nodeId, ONE_SHOT_PARAM_ID, v)}
                />
              </DockPopSection>
              <DockPopSection title="Seed">
                <div className={seedUsed ? undefined : "sequencer-editor__idle"}>
                  <DockField
                    value={String(seed)}
                    width="3.5rem"
                    hint="Seed of the Chance and Random rolls. Same seed, same rolls"
                    onCommit={intCommit(SEED_MIN, SEED_MAX, (v) => commitParam(nodeId, SEED_PARAM_ID, v))}
                  />
                  <div className="dock-pop-note">Used by Chance below 100% and by Random direction.</div>
                </div>
              </DockPopSection>
            </DockMenu>
            <DockMenu label="Key" value={keyValue} compact={compact} hint="Root, octave and scale the steps play in. The node's own settings">
              <DockPopSection title="Root">
                <DockRootGrid names={KEY_NAMES} value={keyRoot} onChange={(k) => commitParam(nodeId, KEY_PARAM_ID, k)} />
              </DockPopSection>
              <DockPopSection title="Octave">
                <DockSegmented
                  options={Array.from({ length: MAX_OCTAVE - MIN_OCTAVE + 1 }, (_, i) => ({ value: MIN_OCTAVE + i, label: octaveLabel(MIN_OCTAVE + i) }))}
                  value={octave}
                  onChange={(v) => commitParam(nodeId, OCTAVE_PARAM_ID, v)}
                />
              </DockPopSection>
              <DockPopSection title="Scale">
                <DockChoiceList
                  options={SCALE_CHOICE_LABELS.map((label, i) => ({ value: i, label }))}
                  value={scaleChoice}
                  onChange={(v) => commitParam(nodeId, SCALE_PARAM_ID, v)}
                />
                <div className="dock-pop-note">Played pitches snap to this scale.</div>
              </DockPopSection>
            </DockMenu>
            <button
              type="button"
              onClick={() => setCellW(nodeId, null)}
              aria-pressed={fitting}
              className={chipButtonClass(fitting ? "selected" : "neutral")}
              data-hint="Fit every step in the width   [Ctrl]+[Wheel]: zoom time"
            >
              Fit
            </button>
          </>
        }
      />

      <div className="dock-subbar">
        <DockScope
          text={scopeText}
          selected={selection !== null}
          hint={selection ? "The selected steps: Generate, Transform and Edit act on them" : "Nothing selected: Generate, Transform and Edit act on every step   [Drag] the ruler to select"}
          onClear={() => setSelection(null)}
        />
        <span className="dock-separator" aria-hidden />
        <span className="sequencer-editor__target" data-hint="The row Randomize, Reverse and Invert act on   [Click] a row label in the grid to change it">
          <span className="dock-field-label">Target</span>
          <span className="sequencer-editor__swatch" style={{ background: rowColor(targetRow) }} />
          <span style={{ color: rowColor(targetRow) }}>{targetName}</span>
        </span>
        <span className="dock-subbar__spacer" />

        <DockMenu value="Generate" onOpenChange={setGenerateOpen} hint="Randomize the target row, or spread Euclid hits on the Gate row">
          <DockPopSection
            title={
              <>
                Randomize · <span style={{ color: rowColor(targetRow) }}>{targetName}</span>
              </>
            }
          >
            <DockPopRow>
              {valueSpec && targetRow !== "gate" ? (
                <>
                  <DockField
                    label="Min"
                    width="3rem"
                    value={String(minMax[targetRow].min)}
                    hint={`Lowest ${targetName} a roll can give`}
                    onCommit={intCommit(valueSpec.min, valueSpec.max, (v) => setRowMinMax(targetRow, "min", v))}
                  />
                  <DockField
                    label="Max"
                    width="3rem"
                    value={String(minMax[targetRow].max)}
                    hint={`Highest ${targetName} a roll can give`}
                    onCommit={intCommit(valueSpec.min, valueSpec.max, (v) => setRowMinMax(targetRow, "max", v))}
                  />
                </>
              ) : (
                <DockField
                  label="Density"
                  width="3rem"
                  value={String(density)}
                  suffix="%"
                  hint="How many steps in range a roll turns on"
                  onCommit={intCommit(0, 100, setDensity)}
                />
              )}
            </DockPopRow>
            <DockPopRow>
              <DockPopAction
                keepOpen
                disabled={!canRandomize}
                onClick={randomize}
                hint={targetRow === "gate" ? `Re-roll which of ${scopeWords} are on` : `Roll a random ${targetName} between Min and Max on ${scopeWords} that are on`}
              >
                Randomize
              </DockPopAction>
              <span className="dock-field__suffix">{scopeText}</span>
            </DockPopRow>
          </DockPopSection>
          <DockPopSection title="Euclid · Gate">
            <DockPopRow>
              <DockField
                label="Hits"
                width="2.75rem"
                value={String(hits)}
                suffix={`/ ${rangeLength}`}
                hint="How many steps in range are on"
                onCommit={intCommit(0, rangeLength, setEuclidHits)}
              />
              <DockField
                label="Rotate"
                width="2.75rem"
                value={String(rotation)}
                hint="Rotate the hits right by this many steps"
                onCommit={intCommit(0, Math.max(0, rangeLength - 1), setEuclidRotation)}
              />
            </DockPopRow>
            <DockPopRow>
              <DockPopAction
                keepOpen
                onClick={() => commit(euclidGates(notes, range, hits, rotation, stepLengthBeats))}
                hint="Spread the hits as evenly as possible over the range. Sets the Gate row"
              >
                Euclid
              </DockPopAction>
            </DockPopRow>
          </DockPopSection>
        </DockMenu>

        <DockMenu value="Transform" hint="Shift, reverse or invert the steps">
          <DockPopSection title="Time">
            <DockMenuItem label="Shift left" shortcut="Alt+←" disabled={!canShift} onSelect={() => shift(-1)} hint={`Move ${scopeWords}, every row, one step left, wrapping inside the range`} />
            <DockMenuItem label="Shift right" shortcut="Alt+→" disabled={!canShift} onSelect={() => shift(1)} hint={`Move ${scopeWords}, every row, one step right, wrapping inside the range`} />
          </DockPopSection>
          <DockPopSection title="Order">
            <DockMenuItem
              label={`Reverse ${targetName}`}
              disabled={!canReverse}
              onSelect={() => commit(reverseRow(notes, targetRow, range, stepLengthBeats))}
              hint={`Mirror ${targetName} inside the range`}
            />
          </DockPopSection>
          <DockPopSection title="Values">
            <DockMenuItem
              label={`Invert ${targetName}`}
              disabled={!canInvert}
              onSelect={() => commit(invertRow(notes, targetRow, range, stepLengthBeats))}
              hint={targetRow === "gate" ? "Flip every step in range on or off" : `Mirror each ${targetName} around the middle of its range`}
            />
          </DockPopSection>
        </DockMenu>

        <DockMenu value="Edit" hint="Copy, paste, duplicate, clear, with their shortcuts">
          <DockMenuItem label="Copy" shortcut="Ctrl+C" onSelect={copy} hint={`Copy ${scopeWords}, every row`} />
          <DockMenuItem label="Paste" shortcut="Ctrl+V" disabled={!clip} onSelect={paste} hint="Paste at the range start, wrapping past the end" />
          <DockMenuItem label="Duplicate" shortcut="Ctrl+D" disabled={!canDuplicate} onSelect={duplicate} hint="Repeat the selected steps right after themselves, cut off at the last step" />
          <DockMenuItem label={selection ? "Clear" : "Clear all"} shortcut={selection ? "Del" : undefined} disabled={activeInRange === 0} onSelect={clear} hint={`Turn ${scopeWords} off`} />
        </DockMenu>
      </div>

      <div ref={frameRef} onWheel={scrollSideways} className="nowheel node-editor-chrome__scroll-frame sequencer-editor__scroll">
        <SequencerStepMenu gestures={gestures} note={menuNote}>
        <div ref={setGridRef} className="sequencer-editor__grid" style={{ width: LABEL_W + numSteps * cellW + TAIL_W, height: gridHeight }}>
          <div className="sequencer-editor__row sequencer-editor__row--ruler" style={{ height: RULER_H }}>
            <div className="sequencer-editor__label sequencer-editor__label--ruler" style={{ width: LABEL_W }} />
            <div className="sequencer-editor__strip sequencer-editor__ruler" onPointerDown={beginSelect} onContextMenu={(e) => e.preventDefault()} data-hint="[Drag]: select steps   [←/→]: move selection   [Shift+←/→]: resize   [Alt+←/→]: shift steps   [↑/↓]: target row   [Esc]: all steps again">
              {Array.from({ length: numSteps }, (_, step) => (
                <div
                  key={step}
                  className={`sequencer-editor__tick${isBarStart(step) ? " sequencer-editor__tick--bar" : isBeatStart(step) ? " sequencer-editor__tick--beat" : ""}`}
                  style={{ width: cellW }}
                >
                  {tickLabel(step)}
                </div>
              ))}
            </div>
            {renderTail(null)}
          </div>

          {ALL_ROWS.map((row) => (
            <div key={row} className="sequencer-editor__row" style={{ height: rowHeight(row) }}>
              <button
                type="button"
                className={`sequencer-editor__label sequencer-editor__label--${row}${targetRow === row ? " sequencer-editor__label--target" : ""}`}
                style={{ width: LABEL_W }}
                onClick={() => setTargetRow(row)}
                onContextMenu={(e) => e.preventDefault()}
                data-hint={`${ROW_LABELS[row]}   [Click]: make it the target of Randomize, Reverse and Invert`}
              >
                {SHORT_LABELS[row]}
              </button>
              <div
                ref={(el) => {
                  stripRefs.current[row] = el;
                }}
                className="sequencer-editor__strip"
                onPointerDown={gestures.onPointerDown}
                onPointerMove={gestures.onPointerMove}
                onPointerLeave={gestures.onPointerLeave}
                onDoubleClick={gestures.onDoubleClick}
              >
                {Array.from({ length: numSteps }, (_, step) => (row === "gate" ? renderGateCell(step) : renderValueCell(row, step)))}
                {row !== "gate" && ROW_SPECS[row].bipolar && (
                  <div className="sequencer-lane__zero" style={{ top: (1 - fractionOf(0, viewRangeFor(row))) * rowHeight(row) }} />
                )}
                {row !== "gate" && renderGuides(row)}
              </div>
              {renderTail(row)}
            </div>
          ))}

          {gestures.edit.editing && gestures.editTarget && (
            <div
              className="sequencer-lane__edit"
              style={{ left: LABEL_W + gestures.editTarget.step * cellW, top: rowTop(gestures.editTarget.row) + 2 }}
              onPointerDown={(e) => e.stopPropagation()}
            >
              <KnobValueText edit={gestures.edit}>{null}</KnobValueText>
            </div>
          )}

          {selection && (
            <div
              className="sequencer-editor__selection-band"
              style={{ left: LABEL_W + range.from * cellW, width: rangeLength * cellW, height: gridHeight }}
            />
          )}

          <PianoRollPlayhead
            numSteps={numSteps}
            patternLengthBeats={patternLengthBeats}
            rowCount={1}
            cellPx={cellW}
            rowPx={gridHeight}
            labelWidthPx={LABEL_W}
            stepLengthBeats={stepLengthBeats}
            anchorPpq={anchorPpq}
            oneShot={isOneShot}
            stepNodeId={forward ? undefined : nodeId}
          />
        </div>
        </SequencerStepMenu>
      </div>
    </div>
  );
}
