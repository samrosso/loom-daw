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
  useRef,
  useState,
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  type WheelEvent as ReactWheelEvent,
} from "react";
import { useGraphStore } from "@/store";
import { useLiveValue } from "@/live/useLive";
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
  CONDITION_SHORT,
  isTied,
} from "@/nodes/sequencerShared";
import {
  ALL_ROWS,
  ROW_LABELS,
  ROW_SPECS,
  VALUE_ROWS,
  clearRange,
  copyRange,
  cycleCondition,
  duplicateRange,
  euclidGates,
  invertRow,
  normalizeRange,
  paintGates,
  pasteClip,
  randomizeGates,
  randomizeRow,
  reverseRow,
  setRowValues,
  shiftRow,
  type SequencerRow,
  type StepRange,
  type ValueRow,
} from "@/nodes/sequencerEdit";
import { useSequencerView } from "@/nodes/sequencerView";
import type { MidiNoteDescriptor } from "@/types";

const CELL_W = 26;
// Matches Piano Roll's keyboard column.
const LABEL_W = 52;
const RULER_H = 20;
const GATE_ROW_H = 26;
// Value rows share height; below minimum, frame scrolls.
const VALUE_ROW_MIN_H = 32;
const VALUE_ROW_MAX_H = 120;
const VALUE_ROW_DEFAULT_H = 48;
const DEFAULT_DENSITY = 50;
const DEFAULT_EUCLID_HITS = 5;
const BEATS_PER_BAR = 4;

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

// Optimistic live value, then undoable commit.
function commitParam(nodeId: number, paramId: number, value: number) {
  const { setParamValueLive, setParamValue } = useGraphStore.getState();
  setParamValueLive(nodeId, paramId, value);
  void setParamValue(nodeId, paramId, value);
}

// Bounded integer from a DockField.
function intCommit(min: number, max: number, onCommit: (v: number) => void) {
  return (text: string) => {
    const parsed = Number(text.replace("%", ""));
    if (Number.isFinite(parsed)) onCommit(clamp(Math.round(parsed), min, max));
  };
}

const rowColor = (row: SequencerRow) => `oklch(var(--loom-seq-${row}))`;

// Drag in progress, keyed by step.
type DrawPreview = { row: "gate"; values: Map<number, boolean> } | { row: ValueRow; values: Map<number, number> };

export function SequencerEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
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
  const [preview, setPreview] = useState<DrawPreview | null>(null);
  const rootRef = useRef<HTMLDivElement>(null);
  const rootW = useElementWidth(rootRef);
  const compact = rootW > 0 && rootW < DOCK_COMPACT_PX;

  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);
  const conditionPress = useRef<{ x: number; y: number } | null>(null);

  // Value rows fill the panel height.
  const [frameHeight, setFrameHeight] = useState(0);
  const observerRef = useRef<ResizeObserver | null>(null);
  const frameRef = useCallback((el: HTMLDivElement | null) => {
    observerRef.current?.disconnect();
    observerRef.current = null;
    if (!el) return;
    const observer = new ResizeObserver(() => setFrameHeight(el.clientHeight));
    observer.observe(el);
    observerRef.current = observer;
  }, []);

  if (!node) return null;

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
  // Non-Forward playhead follows the reported step.
  const forward = direction === DIRECTION_FORWARD;
  const stepLengthBeats = stepLengthBeatsForRateIndex(rateIndex);
  const patternLengthBeats = data.patternLengthBeats ?? patternLengthFromNumSteps(DEFAULT_STEP_COUNT, stepLengthBeats);
  const numSteps = numStepsFromPatternLength(patternLengthBeats, stepLengthBeats);
  const range: StepRange = selection ? normalizeRange(selection, numSteps) : { from: 0, to: numSteps - 1 };
  const rangeLength = range.to - range.from + 1;
  const valueRowHeight = fitValueRowHeight(frameHeight);
  const rowHeight = (row: SequencerRow) => (row === "gate" ? GATE_ROW_H : valueRowHeight);
  const gridHeight = RULER_H + ALL_ROWS.reduce((h, r) => h + rowHeight(r), 0);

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

  // Cancelled pointers drop the gesture and listeners.
  function trackDrag(onMove: (ev: PointerEvent) => void, onUp: () => void) {
    function cleanup() {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", handleUp);
      window.removeEventListener("pointercancel", handleCancel);
      dragCleanupRef.current = null;
    }
    function handleUp() {
      cleanup();
      onUp();
    }
    function handleCancel() {
      cleanup();
      setPreview(null);
    }
    dragCleanupRef.current?.();
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", handleUp);
    window.addEventListener("pointercancel", handleCancel);
    dragCleanupRef.current = cleanup;
  }

  // Step under a pointer x.
  const stepAt = (rect: DOMRect, clientX: number) =>
    clamp(Math.floor((clientX - rect.left) / CELL_W), 0, numSteps - 1);

  function beginSelect(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.preventDefault();
    focusPanel();
    const rect = e.currentTarget.getBoundingClientRect();
    const anchor = stepAt(rect, e.clientX);
    setSelection({ from: anchor, to: anchor });
    trackDrag(
      (ev) => setSelection({ from: anchor, to: stepAt(rect, ev.clientX) }),
      () => {}
    );
  }

  function beginGatePaint(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.preventDefault();
    focusPanel();
    setTargetRow("gate");
    const rect = e.currentTarget.getBoundingClientRect();
    const first = stepAt(rect, e.clientX);
    const turnOn = findStep(notes, first, stepLengthBeats) == null;
    const values = new Map<number, boolean>([[first, turnOn]]);
    let last = first;
    setPreview({ row: "gate", values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = stepAt(rect, ev.clientX);
        const lo = Math.min(last, step);
        const hi = Math.max(last, step);
        for (let s = lo; s <= hi; s++) values.set(s, turnOn);
        last = step;
        setPreview({ row: "gate", values: new Map(values) });
      },
      () => {
        setPreview(null);
        commit(paintGates(notes, values, stepLengthBeats));
      }
    );
  }

  function beginValueDraw(e: ReactPointerEvent<HTMLDivElement>, row: ValueRow) {
    if (e.button !== 0) return;
    e.preventDefault();
    focusPanel();
    setTargetRow(row);
    const spec = ROW_SPECS[row];
    const rect = e.currentTarget.getBoundingClientRect();
    const valueAt = (clientY: number) =>
      Math.round(clamp(spec.max - ((clientY - rect.top) / rect.height) * (spec.max - spec.min), spec.min, spec.max));
    const values = new Map<number, number>();
    const put = (step: number, value: number) => {
      if (findStep(notes, step, stepLengthBeats)) values.set(step, value);
    };
    let lastStep = stepAt(rect, e.clientX);
    let lastValue = valueAt(e.clientY);
    put(lastStep, lastValue);
    setPreview({ row, values: new Map(values) });
    trackDrag(
      (ev) => {
        const step = stepAt(rect, ev.clientX);
        const value = valueAt(ev.clientY);
        // Interpolate skipped steps on fast drags.
        const span = Math.abs(step - lastStep);
        for (let k = 0; k <= span; k++) {
          const s = lastStep + Math.sign(step - lastStep) * k;
          put(s, span === 0 ? value : Math.round(lastValue + ((value - lastValue) * k) / span));
        }
        lastStep = step;
        lastValue = value;
        setPreview({ row, values: new Map(values) });
      },
      () => {
        setPreview(null);
        if (values.size > 0) commit(setRowValues(notes, row, values, stepLengthBeats));
      }
    );
  }

  // Condition is cycled on click, never drawn.
  function pressCondition(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.preventDefault();
    focusPanel();
    setTargetRow("condition");
    conditionPress.current = { x: e.clientX, y: e.clientY };
  }

  function cycleConditionAt(e: React.MouseEvent<HTMLDivElement>) {
    const press = conditionPress.current;
    conditionPress.current = null;
    if (!press || e.detail >= 2 || Math.hypot(e.clientX - press.x, e.clientY - press.y) > 4) return;
    const step = stepAt(e.currentTarget.getBoundingClientRect(), e.clientX);
    const note = findStep(notes, step, stepLengthBeats);
    if (note) commit(setRowValues(notes, "condition", new Map([[step, cycleCondition(note, e.shiftKey ? -1 : 1)]]), stepLengthBeats));
  }

  function resetConditionAt(e: React.MouseEvent<HTMLDivElement>) {
    const step = stepAt(e.currentTarget.getBoundingClientRect(), e.clientX);
    if (findStep(notes, step, stepLengthBeats)) {
      commit(setRowValues(notes, "condition", new Map([[step, ROW_SPECS.condition.defaultValue]]), stepLengthBeats));
    }
  }

  const scopeText = selection
    ? range.from === range.to
      ? `Step ${range.from + 1}`
      : `Steps ${range.from + 1}-${range.to + 1}`
    : `All steps · ${numSteps}`;
  const scopeWords = selection ? "the selected steps" : "every step";

  // By beat position, so slow Rates draw bars.
  const beatOf = (step: number) => step * stepLengthBeats;
  const isWhole = (v: number) => Math.abs(v - Math.round(v)) < 1e-9;
  const isBarStart = (step: number) => isWhole(beatOf(step) / BEATS_PER_BAR);
  const isBeatStart = (step: number) => isWhole(beatOf(step));

  function cellClass(step: number): string {
    if (isBarStart(step)) return "sequencer-editor__cell sequencer-editor__cell--bar";
    if (isBeatStart(step)) return "sequencer-editor__cell sequencer-editor__cell--beat";
    return "sequencer-editor__cell";
  }

  function renderGateCell(step: number) {
    const note = findStep(notes, step, stepLengthBeats);
    const on = preview?.row === "gate" && preview.values.has(step) ? preview.values.get(step)! : note != null;
    // A tie into an off step stays drawn.
    const tied = on && isTied(note);
    const into = findStep(notes, step + 1, stepLengthBeats) != null ? `tied into ${step + 2}` : "tied, holds to the next step";
    return (
      <div key={step} className={cellClass(step)} style={{ width: CELL_W }} data-hint={tied ? `Step ${step + 1}: ${into}` : undefined}>
        <div className={`sequencer-editor__gate${on ? " sequencer-editor__gate--on" : ""}${tied ? " sequencer-editor__gate--tied" : ""}`} />
      </div>
    );
  }

  function renderValueCell(row: ValueRow, step: number) {
    const spec = ROW_SPECS[row];
    const note = findStep(notes, step, stepLengthBeats);
    if (!note) return <div key={step} className={cellClass(step)} style={{ width: CELL_W }} />;
    const drawn = preview?.row === row ? (preview.values as Map<number, number>).get(step) : undefined;
    const value = drawn ?? spec.get(note, stepLengthBeats);
    if (spec.display === "label") {
      return (
        <div key={step} className={cellClass(step)} style={{ width: CELL_W }} data-hint={`Step ${step + 1}: ${spec.format(value)}`}>
          <span className="sequencer-editor__cell-label">{CONDITION_SHORT[value] ?? ""}</span>
        </div>
      );
    }
    const span = spec.max - spec.min;
    // Bipolar bars grow from zero.
    const zero = spec.bipolar ? (0 - spec.min) / span : 0;
    const bar = (v: number, extra = "") => {
      const pos = (v - spec.min) / span;
      return (
        <div
          className={`sequencer-editor__bar sequencer-editor__bar--${row}${extra}`}
          style={{ bottom: `${Math.min(zero, pos) * 100}%`, height: `${Math.max(Math.abs(pos - zero), 0.02) * 100}%` }}
        />
      );
    };
    const played = row === "pitch" ? playedStepOffset(value, pitchMod, scaleIntervals) : value;
    const hint = played !== value ? `${spec.format(value)} > ${spec.format(played)}` : spec.format(value);
    return (
      <div key={step} className={cellClass(step)} style={{ width: CELL_W }} data-hint={`Step ${step + 1}: ${hint}`}>
        {played !== value && bar(value, " sequencer-editor__bar--ghost")}
        {bar(played)}
      </div>
    );
  }

  // Dashed Min/Max guides on the target row.
  function renderGuides(row: ValueRow) {
    if (row !== targetRow) return null;
    const spec = ROW_SPECS[row];
    const { min, max } = minMax[row];
    const left = range.from * CELL_W;
    const width = rangeLength * CELL_W;
    return [min, max].map((v, i) => (
      <div
        key={i}
        className="sequencer-editor__guide"
        style={{ left, width, bottom: `${((v - spec.min) / (spec.max - spec.min)) * 100}%` }}
      />
    ));
  }

  const targetName = ROW_LABELS[targetRow];
  const valueSpec = targetRow === "gate" ? null : ROW_SPECS[targetRow];
  const rateLabel = NOTE_DIVISION_LABELS[rateIndex] ?? "1/16";
  const patternValue = `${numSteps} ${numSteps === 1 ? "step" : "steps"} · ${rateLabel} · ${DIRECTION_LABELS[direction] ?? "Forward"}${isOneShot ? " · One-Shot" : ""}`;
  const scaleLabel = SCALE_CHOICE_LABELS[scaleChoice] ?? "Off";
  const keyValue = `${KEY_NAMES[keyRoot] ?? "C"}${octaveLabel(octave)}${scaleChoice > 0 ? ` ${scaleLabel}` : ""}`;

  return (
    <div ref={rootRef} tabIndex={-1} onKeyDown={handleKeyDown} className="curve-lfo-editor sequencer-editor">
      <DockHeader
        meta={
          <span>
            {numSteps} {numSteps === 1 ? "step" : "steps"}
          </span>
        }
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

        <DockMenu value="Generate" hint="Randomize the target row, or spread Euclid hits on the Gate row">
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
        <div className="sequencer-editor__grid" style={{ width: LABEL_W + numSteps * CELL_W, height: gridHeight }}>
          <div className="sequencer-editor__row sequencer-editor__row--ruler" style={{ height: RULER_H }}>
            <div className="sequencer-editor__label sequencer-editor__label--ruler" style={{ width: LABEL_W }} />
            <div className="sequencer-editor__strip sequencer-editor__ruler" onPointerDown={beginSelect} data-hint="[Drag]: select steps   [←/→]: move selection   [Shift+←/→]: resize   [Alt+←/→]: shift steps   [↑/↓]: target row   [Esc]: all steps again">
              {Array.from({ length: numSteps }, (_, step) => (
                <div
                  key={step}
                  className={`sequencer-editor__tick${isBarStart(step) ? " sequencer-editor__tick--bar" : isBeatStart(step) ? " sequencer-editor__tick--beat" : ""}`}
                  style={{ width: CELL_W }}
                >
                  {isBarStart(step) ? Math.round(beatOf(step) / BEATS_PER_BAR) + 1 : null}
                </div>
              ))}
            </div>
          </div>

          {ALL_ROWS.map((row) => (
            <div key={row} className="sequencer-editor__row" style={{ height: rowHeight(row) }}>
              <button
                type="button"
                className={`sequencer-editor__label sequencer-editor__label--${row}${targetRow === row ? " sequencer-editor__label--target" : ""}`}
                style={{ width: LABEL_W }}
                onClick={() => setTargetRow(row)}
                data-hint={`${ROW_LABELS[row]}   [Click]: make it the target of Randomize, Reverse and Invert`}
              >
                {SHORT_LABELS[row]}
              </button>
              <div
                className="sequencer-editor__strip"
                onPointerDown={(e) =>
                  row === "gate" ? beginGatePaint(e) : row === "condition" ? pressCondition(e) : beginValueDraw(e, row)
                }
                onClick={row === "condition" ? cycleConditionAt : undefined}
                onDoubleClick={row === "condition" ? resetConditionAt : undefined}
              >
                {Array.from({ length: numSteps }, (_, step) => (row === "gate" ? renderGateCell(step) : renderValueCell(row, step)))}
                {row !== "gate" && renderGuides(row)}
              </div>
            </div>
          ))}

          {selection && (
            <div
              className="sequencer-editor__selection-band"
              style={{ left: LABEL_W + range.from * CELL_W, width: rangeLength * CELL_W, height: gridHeight }}
            />
          )}

          <PianoRollPlayhead
            numSteps={numSteps}
            patternLengthBeats={patternLengthBeats}
            rowCount={1}
            cellPx={CELL_W}
            rowPx={gridHeight}
            labelWidthPx={LABEL_W}
            stepLengthBeats={stepLengthBeats}
            anchorPpq={anchorPpq}
            oneShot={isOneShot}
            stepNodeId={forward ? undefined : nodeId}
          />
        </div>
      </div>
    </div>
  );
}
