/**
 * The Sequencer node: a monophonic step sequencer
 * (Source/Nodes/SequencerProcessor.h). One MIDI Out port, meant to be wired
 * straight into a Sampler's MIDI In (SamplerProcessor::rootNote is also 60/
 * C3, matching this node's own Key default, so a step plays back with no
 * transposition unless Key/Octave are changed).
 *
 * Layout, top to bottom:
 * - Header: name, Rate, Length, Edit. Four controls; Key, Octave and the
 *   old row toggles moved to the footer or became lenses.
 * - The step lane (SequencerLane.tsx): a gate strip over one value lane,
 *   lens tabs choosing Velocity, Decay, Pitch, Chance, Ratchet or
 *   Condition. Per-step values
 *   are carried on each step's own note (velocity, lengthBeats, pitch,
 *   chance, ratchet, condition), never node-level params.
 * - Footer, three rows across the full width. Selects: Key, Octave and
 *   Scale (the shared pitch every step adds its offset to, fixedPitch + key
 *   + octave*12, snapped to the Scale when one is on) and Direction, each
 *   labelled above. Knobs: Swing, then Velocity, Decay, Pitch and Chance
 *   Mod, one shared modulatable offset per value applied to every step
 *   alike (one modulation target per step would mean up to 128 Control
 *   ports, a scope call confirmed with the user, see SequencerProcessor.h).
 *   Playback: Loop or One-Shot as a real two-way choice, and Seed.
 *
 * The selects use a bespoke label-over-select cell (ParamSelectField)
 * rather than DeviceNode.tsx's ParamKnob select branch, which reserves a
 * label column wide enough for a plugin's longest param names. Octave's
 * dropdown shows the classic octave number (sequencerShared.ts's
 * octaveLabel), the backend stores the signed shift.
 *
 * Deliberately NOT wrapped in <NodeResizer> (unlike PianoRollNode). The
 * node is always one width, sixteen COLUMN_W steps, and a step is always
 * COLUMN_W wide whatever the Rate: a Rate change keeps the step count
 * (setSequencerRate rescales the pattern), so only the length in beats
 * moves. More than sixteen steps scroll; fewer leave the window part empty.
 */
import { memo, useCallback, useRef } from "react";
import { type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useLiveValue } from "@/live/useLive";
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
} from "@/nodes/sequencerShared";
import { COLUMN_W, SequencerLane } from "@/nodes/SequencerLane";
import type { MidiNoteDescriptor, ParamDescriptor, PortDescriptor } from "@/types";

// The node's fixed content width, whatever the Rate or length.
const WINDOW_W = 16 * COLUMN_W;

// Wide enough for the longest Rate label ("16/1").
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

// Optimistic live value, then the undo-tracked commit: ParamKnob's own
// contract for a discrete choice.
function commitParam(nodeId: number, paramId: number, value: number) {
  const { setParamValueLive, setParamValue } = useGraphStore.getState();
  setParamValueLive(nodeId, paramId, value);
  void setParamValue(nodeId, paramId, value);
}

// One footer select cell: its name above, the select filling the cell.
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

// The step grid's own note-value (1/32 .. 16/1). Deliberately NOT
// ParamSelectField: a Rate change must go through setSequencerRate, which
// rescales the whole stored pattern (ProjectController::setSequencerRate).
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

// Loop or One-Shot: a two-way choice, so two chips rather than a knob.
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

// Seed is a whole number: drag it or click to type. Commits once per drag
// or typed Enter/blur, so a drag is one undo step.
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
  const isOneShot = (oneShotParam?.value ?? 0) >= 0.5;
  // Live pattern anchor (SequencerProcessor.h's Trigger/One-Shot DESIGN
  // NOTE). Changes rarely, unlike the ~30Hz ppq the playhead isolates.
  const anchorPpq = useLiveValue("sequencerAnchors", nodeId, 0);
  const stepLengthBeats = stepLengthBeatsForRateIndex(rateParam?.value);
  // At least 1: at Rate 1/1 and slower, round(1 / stepLengthBeats) is 0.
  const stepsPerBeat = Math.max(1, Math.round(1 / stepLengthBeats));
  const patternLengthBeats = data.patternLengthBeats ?? patternLengthFromNumSteps(16, stepLengthBeats);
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

  // The lane commits whole note arrays. Read the length through a ref so
  // the callback stays stable and the lane's memo holds.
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
        <RateSelectField rateIndex={Math.round(rateParam?.value ?? 1)} onChange={changeRate} />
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
            {/* A param someone already wired to a Control edge keeps its
                knob, so the wire and its "mod" toggle stay reachable. */}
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
