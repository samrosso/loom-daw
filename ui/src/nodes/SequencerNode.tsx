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
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DraftLengthField } from "@/lib/length/LengthField";
import { NOTE_DIVISION_LABELS } from "@/lib/length/lengthUnits";
import { Select, type SelectOption } from "@/lib/Select";
import { clamp } from "@/lib/math";
import {
  DEFAULT_RATE_DIVISION_INDEX,
  MAX_STEPS,
  MIN_STEPS,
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
  DIRECTION_FORWARD,
  scaleIntervalsForChoice,
  numStepsFromPatternLength,
  patternLengthFromNumSteps,
  stepLengthBeatsForRateIndex,
  DEFAULT_STEP_COUNT,
} from "@/nodes/sequencerShared";
import { COLUMN_W, SequencerLane } from "@/nodes/SequencerLane";
import { SequencerKeyMenu, SequencerPatternMenu } from "@/nodes/SequencerMenus";
import { portsByDirection } from "@/lib/ports";
import type { MidiNoteDescriptor, ParamDescriptor } from "@/types";

// Fixed content width.
const WINDOW_W = 16 * COLUMN_W;
const RATE_OPTIONS: SelectOption[] = NOTE_DIVISION_LABELS.map((label, i) => ({ value: i, label }));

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

function SequencerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];
  const param = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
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
  const changeLength = (beats: number) => {
    const steps = clamp(Math.round(beats / stepLengthBeats), MIN_STEPS, MAX_STEPS);
    const length = patternLengthFromNumSteps(steps, stepLengthBeats);
    void setSequencerSteps(nodeId, notes.filter((n) => n.startBeat < length - 1e-9), length);
  };
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  // Wired params keep their knob reachable.
  const wiredKnobs = [oneShotParam, seedParam].filter(
    (p): p is ParamDescriptor => p !== undefined && p.mappedControlPort != null
  );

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
        <SequencerPatternMenu nodeId={nodeId} data={data} timing={false} className="nodrag" />
        <SequencerKeyMenu nodeId={nodeId} data={data} className="nodrag" />
        <button
          type="button"
          onClick={() => openNodeEditor(nodeId, "sequencer")}
          className={chipButtonClass("action")}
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
        <ParamCell name="Length" title="Steps past a shorter length are dropped">
          <DraftLengthField
            beats={patternLengthBeats}
            onCommit={changeLength}
            min={MIN_STEPS * stepLengthBeats}
            max={MAX_STEPS * stepLengthBeats}
          />
        </ParamCell>
        <ParamCell name="Rate" title="The note value one step stands for. The pattern keeps its steps">
          <Select
            options={RATE_OPTIONS}
            value={Math.round(rateParam?.value ?? DEFAULT_RATE_DIVISION_INDEX)}
            onChange={(v) => void setSequencerRate(nodeId, Math.round(v))}
          />
        </ParamCell>
        <div className="sequencer-node__knobs">
          {[swingParam, ...modParams, ...wiredKnobs].map(
            (p) => p && <SequencerParamKnob key={p.id} nodeId={nodeId} param={p} />
          )}
        </div>
      </div>
    </div>
  );
}

export const SequencerNode = memo(SequencerNodeImpl);
