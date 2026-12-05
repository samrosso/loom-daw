/**
 * Sequencer node: a monophonic step sequencer.
 * Default Key 60 matches SamplerProcessor::rootNote.
 * Per-step values live on each step's note.
 * Mod knobs offset all steps alike.
 * Per-step targets would need up to 128 ports.
 * Fixed width; no NodeResizer. Extra steps scroll.
 */
import { memo, useCallback, useRef } from "react";
import { type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useLiveValue } from "@/live/useLive";
import { edgesTargeting } from "@/store/selectors";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { chipButtonClass } from "@/lib/buttonStyles";
import { Select, type SelectOption } from "@/lib/Select";
import { LengthField } from "@/lib/length/LengthField";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";
import { NOTE_DIVISION_LABELS } from "@/lib/length/lengthUnits";
import {
  MIN_STEPS,
  MAX_STEPS,
  KEY_PARAM_ID,
  OCTAVE_PARAM_ID,
  VELOCITY_MOD_PARAM_ID,
  DECAY_MOD_PARAM_ID,
  RATE_PARAM_ID,
  ONE_SHOT_PARAM_ID,
  PITCH_MOD_PARAM_ID,
  CHANCE_MOD_PARAM_ID,
  SEED_PARAM_ID,
  SWING_PARAM_ID,
  DIRECTION_PARAM_ID,
  SCALE_PARAM_ID,
  DIRECTION_LABELS,
  DIRECTION_FORWARD,
  SCALE_CHOICE_LABELS,
  scaleIntervalsForChoice,
  KEY_NAMES,
  MIN_OCTAVE,
  MAX_OCTAVE,
  octaveLabel,
  clamp,
  numStepsFromPatternLength,
  patternLengthFromNumSteps,
  stepLengthBeatsForRateIndex,
  DEFAULT_STEP_COUNT,
  DEFAULT_RATE_DIVISION_INDEX,
} from "@/nodes/sequencerShared";
import { COLUMN_W, SequencerLane } from "@/nodes/SequencerLane";
import type { MidiNoteDescriptor, ParamDescriptor, PortDescriptor } from "@/types";

// Fixed content width.
const WINDOW_W = 16 * COLUMN_W;

// Fits "16/1".
const RATE_SELECT_WIDTH_CLASS = "sequencer-node__rate-select";

const KEY_OPTIONS: SelectOption[] = KEY_NAMES.map((name, i) => ({ value: i, label: name }));
const DIRECTION_OPTIONS: SelectOption[] = DIRECTION_LABELS.map((label, i) => ({ value: i, label }));
const SCALE_OPTIONS: SelectOption[] = SCALE_CHOICE_LABELS.map((label, i) => ({ value: i, label }));
const RATE_OPTIONS: SelectOption[] = NOTE_DIVISION_LABELS.map((label, i) => ({ value: i, label }));
const OCTAVE_OPTIONS: SelectOption[] = Array.from({ length: MAX_OCTAVE - MIN_OCTAVE + 1 }, (_, i) => {
  const value = MIN_OCTAVE + i;
  return { value, label: octaveLabel(value) };
});

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Optimistic live value, then undoable commit.
function commitParam(nodeId: number, paramId: number, value: number) {
  const { setParamValueLive, setParamValue } = useGraphStore.getState();
  setParamValueLive(nodeId, paramId, value);
  void setParamValue(nodeId, paramId, value);
}

// One footer select cell.
function ParamSelectField({ nodeId, param, options }: { nodeId: number; param: ParamDescriptor; options: SelectOption[] }) {
  return (
    <div className="sequencer-node__cell">
      <span className="sequencer-node__cell-label">{param.name}</span>
      <Select
        options={options}
        value={Math.round(param.value)}
        onChange={(v) => commitParam(nodeId, param.id, v)}
      />
    </div>
  );
}

// Rate must use setSequencerRate, which rescales the pattern.
function RateSelectField({ rateIndex, onChange }: { rateIndex: number; onChange: (rateIndex: number) => void }) {
  return (
    <div className="sequencer-node__select-field" title="Rate: the note-value one step represents">
      <span>Rate</span>
      <Select className={RATE_SELECT_WIDTH_CLASS} options={RATE_OPTIONS} value={rateIndex} onChange={onChange} />
    </div>
  );
}

function SequencerParamKnob({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  return (
    <ParamKnob
      nodeId={nodeId}
      paramId={param.id}
      name={param.name}
      value={param.value}
      rangeStart={param.rangeStart}
      rangeEnd={param.rangeEnd}
      resetValue={param.resetValue}
      stepped={param.stepped}
      logarithmic={param.logarithmic}
      mappedControlPort={param.mappedControlPort}
      kind="sequencer"
    />
  );
}

// Loop or One-Shot as two chips.
function PlaybackChoice({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  const oneShot = param.value >= 0.5;
  const choose = (next: boolean) => {
    if (next !== oneShot) commitParam(nodeId, param.id, next ? 1 : 0);
  };
  return (
    <div className="param-chips sequencer-node__playback" role="radiogroup" aria-label="Playback">
      <button
        type="button"
        role="radio"
        aria-checked={!oneShot}
        onClick={() => choose(false)}
        className={chipButtonClass(oneShot ? "neutral" : "selected")}
        title="Loop the pattern while the transport plays"
      >
        Loop
      </button>
      <button
        type="button"
        role="radio"
        aria-checked={oneShot}
        onClick={() => choose(true)}
        className={chipButtonClass(oneShot ? "selected" : "neutral")}
        title="Play one pass per Trigger or transport start, then stop"
      >
        One-Shot
      </button>
    </div>
  );
}

// One undo step per drag or typed commit.
function SeedField({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  return (
    <label className="sequencer-node__select-field" title="Seed of the Chance rolls. Same seed, same skipped steps.">
      <span>Seed</span>
      <DragNumberInput
        min={param.rangeStart}
        max={param.rangeEnd}
        decimals={0}
        value={Math.round(param.value)}
        onCommit={(v) => {
          if (v !== null) commitParam(nodeId, param.id, v);
        }}
        className="nodrag nowheel sequencer-node__seed"
      />
    </label>
  );
}

function SequencerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];
  const param = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const keyParam = param(KEY_PARAM_ID);
  const octaveParam = param(OCTAVE_PARAM_ID);
  const rateParam = param(RATE_PARAM_ID);
  const oneShotParam = param(ONE_SHOT_PARAM_ID);
  const seedParam = param(SEED_PARAM_ID);
  const swingParam = param(SWING_PARAM_ID);
  const directionParam = param(DIRECTION_PARAM_ID);
  const scaleParam = param(SCALE_PARAM_ID);
  const forward = Math.round(directionParam?.value ?? DIRECTION_FORWARD) === DIRECTION_FORWARD;
  const scaleIntervals = scaleIntervalsForChoice(scaleParam?.value);
  const modParams = [VELOCITY_MOD_PARAM_ID, DECAY_MOD_PARAM_ID, PITCH_MOD_PARAM_ID, CHANCE_MOD_PARAM_ID]
    .map(param)
    .filter((p): p is ParamDescriptor => p !== undefined);
  const pitchModParam = param(PITCH_MOD_PARAM_ID);
  const pitchModulated = useGraphStore((s) => edgesTargeting(s, nodeId, pitchModParam?.mappedControlPort).length > 0);
  const isOneShot = (oneShotParam?.value ?? 0) >= 0.5;
  // Pattern anchor for Trigger/One-Shot. Changes rarely.
  const anchorPpq = useLiveValue("sequencerAnchors", nodeId, 0);
  const stepLengthBeats = stepLengthBeatsForRateIndex(rateParam?.value);
  // At least 1: slow Rates round to 0.
  const stepsPerBeat = Math.max(1, Math.round(1 / stepLengthBeats));
  const patternLengthBeats = data.patternLengthBeats ?? patternLengthFromNumSteps(DEFAULT_STEP_COUNT, stepLengthBeats);
  const numSteps = numStepsFromPatternLength(patternLengthBeats, stepLengthBeats);

  const setSequencerSteps = useGraphStore((s) => s.setSequencerSteps);
  const setSequencerRate = useGraphStore((s) => s.setSequencerRate);
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);

  function changePatternLength(beats: number) {
    if (!Number.isFinite(beats)) return;
    const count = clamp(numStepsFromPatternLength(beats, stepLengthBeats), MIN_STEPS, MAX_STEPS);
    const newLength = patternLengthFromNumSteps(count, stepLengthBeats);
    const trimmed = notes.filter((n) => n.startBeat < newLength - 1e-9);
    void setSequencerSteps(nodeId, trimmed, newLength);
  }

  function changeRate(rateIndex: number) {
    if (!Number.isFinite(rateIndex)) return;
    void setSequencerRate(nodeId, clamp(Math.round(rateIndex), 0, NOTE_DIVISION_LABELS.length - 1));
  }

  // Ref keeps the callback stable for memo.
  const lengthRef = useRef(patternLengthBeats);
  lengthRef.current = patternLengthBeats;
  const commitSteps = useCallback(
    (next: MidiNoteDescriptor[]) => void setSequencerSteps(nodeId, next, lengthRef.current),
    [nodeId, setSequencerSteps]
  );

  return (
    <div className={`sequencer-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="sequencer-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Sequencer" className="sequencer-node__title" />
        <RateSelectField rateIndex={Math.round(rateParam?.value ?? DEFAULT_RATE_DIVISION_INDEX)} onChange={changeRate} />
        <LengthField
          beats={patternLengthBeats}
          onChange={changePatternLength}
          min={MIN_STEPS * stepLengthBeats}
          max={MAX_STEPS * stepLengthBeats}
          className="sequencer-node__length-field"
        />
        <button
          type="button"
          onClick={() => openNodeEditor(nodeId, "sequencer")}
          className={chipButtonClass("neutral")}
          title="Open the editor: every row at once, Randomize, Euclid, Shift, Reverse, Invert, Copy and Paste"
        >
          Edit
        </button>
      </div>

      <div className="sequencer-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <SequencerLane
        nodeId={nodeId}
        notes={notes}
        numSteps={numSteps}
        windowW={WINDOW_W}
        columnW={COLUMN_W}
        stepLengthBeats={stepLengthBeats}
        stepsPerBeat={stepsPerBeat}
        patternLengthBeats={patternLengthBeats}
        anchorPpq={anchorPpq}
        oneShot={isOneShot}
        swing={swingParam?.value ?? 0}
        scaleIntervals={scaleIntervals}
        pitchMod={pitchModParam?.value ?? 0}
        pitchModulated={pitchModulated}
        forward={forward}
        onCommit={commitSteps}
      />

      <div className="sequencer-node__footer node-box__params" style={{ width: WINDOW_W }}>
        <div className="sequencer-node__selects">
          {keyParam && <ParamSelectField nodeId={nodeId} param={keyParam} options={KEY_OPTIONS} />}
          {octaveParam && <ParamSelectField nodeId={nodeId} param={octaveParam} options={OCTAVE_OPTIONS} />}
          {scaleParam && <ParamSelectField nodeId={nodeId} param={scaleParam} options={SCALE_OPTIONS} />}
          {directionParam && <ParamSelectField nodeId={nodeId} param={directionParam} options={DIRECTION_OPTIONS} />}
        </div>
        <div className="sequencer-node__knobs">
          {swingParam && <SequencerParamKnob nodeId={nodeId} param={swingParam} />}
          {modParams.map((p) => (
            <SequencerParamKnob key={p.id} nodeId={nodeId} param={p} />
          ))}
        </div>
        {(oneShotParam || seedParam) && (
          <div className="sequencer-node__playback-row">
            {/* Wired params keep their knob reachable. */}
            {oneShotParam &&
              (oneShotParam.mappedControlPort != null ? (
                <SequencerParamKnob nodeId={nodeId} param={oneShotParam} />
              ) : (
                <PlaybackChoice nodeId={nodeId} param={oneShotParam} />
              ))}
            {seedParam &&
              (seedParam.mappedControlPort != null ? (
                <SequencerParamKnob nodeId={nodeId} param={seedParam} />
              ) : (
                <SeedField nodeId={nodeId} param={seedParam} />
              ))}
          </div>
        )}
      </div>
    </div>
  );
}

export const SequencerNode = memo(SequencerNodeImpl);
