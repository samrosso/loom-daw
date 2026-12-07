/**
 * Pattern and Key menus, for node header and dock panel.
 * Both edit the node's own params.
 */
import { useGraphStore, type LoomNode } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { NOTE_DIVISION_LABELS } from "@/lib/length/lengthUnits";
import { DockChoiceList, DockField, DockMenu, DockPopSection, DockPopRow, DockRootGrid } from "@/dock/DockControls";
import { ChoiceChips } from "@/lib/ChoiceChips";
import {
  CHANCE_MOD_PARAM_ID,
  DEFAULT_RATE_DIVISION_INDEX,
  DEFAULT_STEP_COUNT,
  DIRECTION_FORWARD,
  DIRECTION_LABELS,
  DIRECTION_PARAM_ID,
  DIRECTION_RANDOM,
  KEY_NAMES,
  KEY_PARAM_ID,
  MAX_OCTAVE,
  MAX_STEPS,
  MIN_OCTAVE,
  MIN_STEPS,
  OCTAVE_PARAM_ID,
  ONE_SHOT_PARAM_ID,
  RATE_PARAM_ID,
  SCALE_CHOICE_LABELS,
  SCALE_PARAM_ID,
  SEED_PARAM_ID,
  chanceOf,
  numStepsFromPatternLength,
  octaveLabel,
  patternLengthFromNumSteps,
  stepLengthBeatsForRateIndex,
} from "@/nodes/sequencerShared";
import { clamp } from "@/lib/math";

type NodeData = LoomNode["data"];

const SEED_MIN = 0;
const SEED_MAX = 9999;
const RATE_OPTIONS = NOTE_DIVISION_LABELS.map((label, i) => ({ value: i, label }));
const DIRECTION_OPTIONS = DIRECTION_LABELS.map((label, i) => ({ value: i, label }));
const OCTAVE_OPTIONS = Array.from({ length: MAX_OCTAVE - MIN_OCTAVE + 1 }, (_, i) => ({
  value: MIN_OCTAVE + i,
  label: octaveLabel(MIN_OCTAVE + i),
}));
const SCALE_OPTIONS = SCALE_CHOICE_LABELS.map((label, i) => ({ value: i, label }));

/** Bounded integer from a DockField. */
export function intCommit(min: number, max: number, onCommit: (v: number) => void) {
  return (text: string) => {
    const parsed = Number(text.replace("%", ""));
    if (Number.isFinite(parsed)) onCommit(clamp(Math.round(parsed), min, max));
  };
}

function paramValue(data: NodeData, id: number, fallback: number): number {
  return data.params.find((p) => p.id === id)?.value ?? fallback;
}

/** Steps, Rate, Direction, Playback and Seed. detail adds Direction and One-Shot to the chip.
 *  timing false leaves Steps and Rate to the node body. */
export function SequencerPatternMenu({
  nodeId,
  data,
  label,
  compact = false,
  detail = false,
  timing = true,
  className = "",
}: {
  nodeId: number;
  data: NodeData;
  label?: string;
  compact?: boolean;
  detail?: boolean;
  timing?: boolean;
  className?: string;
}) {
  const setSequencerSteps = useGraphStore((s) => s.setSequencerSteps);
  const setSequencerRate = useGraphStore((s) => s.setSequencerRate);
  const notes = data.notes ?? [];
  const rateIndex = Math.round(paramValue(data, RATE_PARAM_ID, DEFAULT_RATE_DIVISION_INDEX));
  const direction = Math.round(paramValue(data, DIRECTION_PARAM_ID, DIRECTION_FORWARD));
  const isOneShot = paramValue(data, ONE_SHOT_PARAM_ID, 0) >= 0.5;
  const seed = Math.round(paramValue(data, SEED_PARAM_ID, 0));
  const seedUsed =
    direction === DIRECTION_RANDOM || paramValue(data, CHANCE_MOD_PARAM_ID, 0) < 0 || notes.some((n) => chanceOf(n) < 1);
  const stepLengthBeats = stepLengthBeatsForRateIndex(rateIndex);
  const patternLengthBeats = data.patternLengthBeats ?? patternLengthFromNumSteps(DEFAULT_STEP_COUNT, stepLengthBeats);
  const numSteps = numStepsFromPatternLength(patternLengthBeats, stepLengthBeats);

  function changePatternLength(count: number) {
    const newLength = patternLengthFromNumSteps(clamp(count, MIN_STEPS, MAX_STEPS), stepLengthBeats);
    void setSequencerSteps(nodeId, notes.filter((n) => n.startBeat < newLength - 1e-9), newLength);
  }

  const rateLabel = NOTE_DIVISION_LABELS[rateIndex] ?? "1/16";
  const playLabel = `${DIRECTION_LABELS[direction] ?? "Forward"}${isOneShot ? " · One-Shot" : ""}`;
  let value = timing ? `${numSteps} ${numSteps === 1 ? "step" : "steps"} · ${rateLabel}` : playLabel;
  if (detail && timing) value += ` · ${playLabel}`;

  return (
    <DockMenu
      label={label}
      value={value}
      compact={compact}
      className={className}
      hint={timing ? "Length, Rate, Direction and playback. The node's own settings" : "Direction, playback and Seed"}
    >
      {timing && <>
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
        <ChoiceChips look="segment-wrap"
          options={RATE_OPTIONS}
          value={rateIndex}
          onChange={(i) => void setSequencerRate(nodeId, i)}
          hint="The note value one step stands for. The pattern keeps its steps"
        />
      </DockPopSection>
      </>}
      <DockPopSection title="Direction">
        <ChoiceChips look="segment-wrap" options={DIRECTION_OPTIONS} value={direction} onChange={(i) => commitParam(nodeId, DIRECTION_PARAM_ID, i)} />
      </DockPopSection>
      <DockPopSection title="Playback">
        <ChoiceChips look="segment-wrap"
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
  );
}

/** Root, octave and scale. */
export function SequencerKeyMenu({
  nodeId,
  data,
  label,
  compact = false,
  className = "",
}: {
  nodeId: number;
  data: NodeData;
  label?: string;
  compact?: boolean;
  className?: string;
}) {
  const keyRoot = Math.round(paramValue(data, KEY_PARAM_ID, 0));
  const octave = Math.round(paramValue(data, OCTAVE_PARAM_ID, 0));
  const scaleChoice = Math.round(paramValue(data, SCALE_PARAM_ID, 0));
  const scaleLabel = SCALE_CHOICE_LABELS[scaleChoice] ?? "Off";
  const value = `${KEY_NAMES[keyRoot] ?? "C"}${octaveLabel(octave)}${scaleChoice > 0 ? ` ${scaleLabel}` : ""}`;
  return (
    <DockMenu
      label={label}
      value={value}
      compact={compact}
      className={className}
      hint="Root, octave and scale the steps play in. The node's own settings"
    >
      <DockPopSection title="Root">
        <DockRootGrid names={KEY_NAMES} value={keyRoot} onChange={(k) => commitParam(nodeId, KEY_PARAM_ID, k)} />
      </DockPopSection>
      <DockPopSection title="Octave">
        <ChoiceChips look="segment-wrap" options={OCTAVE_OPTIONS} value={octave} onChange={(v) => commitParam(nodeId, OCTAVE_PARAM_ID, v)} />
      </DockPopSection>
      <DockPopSection title="Scale">
        <DockChoiceList options={SCALE_OPTIONS} value={scaleChoice} onChange={(v) => commitParam(nodeId, SCALE_PARAM_ID, v)} />
        <div className="dock-pop-note">Played pitches snap to this scale.</div>
      </DockPopSection>
    </DockMenu>
  );
}
