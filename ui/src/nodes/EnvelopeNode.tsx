/**
 * Envelope node: ADSR visualizer, synced or ms stages.
 * Param ids are hand-synced with EnvelopeProcessor.h.
 */
import { memo, useState, useEffect, useMemo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { isParamAutomated, useGraphStore, type LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { NodeTitle, ParamCell, ParamKnob, PortRow, GroupExposeButton } from "@/nodes/DeviceNode";
import { NoteLengthMenu } from "@/lib/length/NoteLengthMenu";
import { Knob, KnobValueText, useNumericValueEdit } from "@/lib/knob/Knob";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { formatSignedFixed } from "@/lib/format";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const SYNC_ENABLED_PARAM_ID = 1;
const ATTACK_MS_PARAM_ID = 2;
const ATTACK_DIVISION_PARAM_ID = 3;
const ATTACK_MOD_PARAM_ID = 4;
const DECAY_MS_PARAM_ID = 5;
const DECAY_DIVISION_PARAM_ID = 6;
const DECAY_MOD_PARAM_ID = 7;
const SUSTAIN_PARAM_ID = 8;
const RELEASE_MS_PARAM_ID = 9;
const RELEASE_DIVISION_PARAM_ID = 10;
const RELEASE_MOD_PARAM_ID = 11;
const ATTACK_CURVE_PARAM_ID = 12;
const DECAY_CURVE_PARAM_ID = 13;
const RELEASE_CURVE_PARAM_ID = 14;
const SUSTAIN_LOG_PARAM_ID = 15;
const VELOCITY_PARAM_ID = 16;
// GraphTypes.h kControlSourceQualityParamId.
const QUALITY_PARAM_ID = 500;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Matches beatsPerDivision in EnvelopeProcessor.cpp.
const BEATS_PER_DIVISION = [0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0];
// Matches EnvelopeProcessor::NoteMod.
const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];

// Mirrors resolveStageSeconds in EnvelopeProcessor.cpp, in ms.
function resolveStageMs(synced: boolean, ms: number, division: number, noteMod: number, bpm: number): number {
  if (!synced) return ms;
  const div = Math.min(9, Math.max(0, Math.round(division)));
  const mod = Math.min(2, Math.max(0, Math.round(noteMod)));
  const beatMs = 60000 / Math.max(1, bpm);
  return BEATS_PER_DIVISION[div] * NOTE_MOD_MULTIPLIER[mod] * beatMs;
}

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.preview;
const VIS_MARGIN = 3;

// Visual width of the Sustain plateau.
// Duplicates kSustainPlateauFraction in EnvelopeProcessor.cpp.
const SUSTAIN_PLATEAU_FRACTION = 0.15;

// Mirrors the processor's stage fraction math.
function adsrBreakpoints(attackMs: number, decayMs: number, releaseMs: number) {
  const totalADR = Math.max(1e-9, attackMs + decayMs + releaseMs);
  const drawableFrac = 1 - SUSTAIN_PLATEAU_FRACTION;
  const attackEnd = (attackMs / totalADR) * drawableFrac;
  const decayFrac = (decayMs / totalADR) * drawableFrac;
  const decayEnd = attackEnd + decayFrac;
  const releaseStart = decayEnd + SUSTAIN_PLATEAU_FRACTION;
  const releaseFrac = (releaseMs / totalADR) * drawableFrac;
  return { attackEnd, decayEnd, releaseStart, decayFrac, releaseFrac };
}

// Mirrors curveExponent() in EnvelopeProcessor.cpp.
function curveExponent(curve: number): number {
  return Math.pow(2, -2 * Math.min(1, Math.max(-1, curve)));
}

function valueAtPhase(
  phase: number,
  sustainLevel: number,
  { attackEnd, decayEnd, releaseStart, decayFrac, releaseFrac }: ReturnType<typeof adsrBreakpoints>,
  attackCurve: number,
  decayCurve: number,
  releaseCurve: number,
): number {
  if (phase < attackEnd) return attackEnd > 1e-9 ? Math.pow(phase / attackEnd, curveExponent(attackCurve)) : 1;
  if (phase < decayEnd)
    return decayFrac > 1e-9
      ? 1 + Math.pow((phase - attackEnd) / decayFrac, curveExponent(decayCurve)) * (sustainLevel - 1)
      : sustainLevel;
  if (phase < releaseStart) return sustainLevel;
  return releaseFrac > 1e-9
    ? sustainLevel * (1 - Math.pow((phase - releaseStart) / releaseFrac, curveExponent(releaseCurve)))
    : 0;
}

const CURVE_SAMPLES = 128;

function envelopePath(
  breakpoints: ReturnType<typeof adsrBreakpoints>,
  sustainLevel: number,
  attackCurve: number,
  decayCurve: number,
  releaseCurve: number,
): string {
  const top = VIS_MARGIN;
  const bottom = VIS_HEIGHT - VIS_MARGIN;
  const points: string[] = [];
  for (let i = 0; i <= CURVE_SAMPLES; i++) {
    const phase = i / CURVE_SAMPLES;
    const value = valueAtPhase(phase, sustainLevel, breakpoints, attackCurve, decayCurve, releaseCurve);
    const x = ((phase) * VIS_WIDTH).toFixed(1);
    const y = (bottom - value * (bottom - top)).toFixed(1);
    points.push(`${i === 0 ? "M" : "L"}${x},${y}`);
  }
  return points.join(" ");
}

function EnvelopeVisualizer({
  nodeId,
  attackMs,
  decayMs,
  sustainLevel,
  releaseMs,
  attackCurve,
  decayCurve,
  releaseCurve,
}: {
  nodeId: number;
  attackMs: number;
  decayMs: number;
  sustainLevel: number;
  releaseMs: number;
  attackCurve: number;
  decayCurve: number;
  releaseCurve: number;
}) {
  // Playhead paints on the overlay; canvas stays static.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useVisualizerPlayhead(canvasRef, "envelopePhases", nodeId);
  const curve = useMemo(
    () =>
      envelopePath(adsrBreakpoints(attackMs, decayMs, releaseMs), sustainLevel, attackCurve, decayCurve, releaseCurve),
    [attackMs, decayMs, releaseMs, sustainLevel, attackCurve, decayCurve, releaseCurve]
  );

  return (
    <VizCurvePreview
      ref={canvasRef}
      d={curve}
      viewW={VIS_WIDTH}
      viewH={VIS_HEIGHT}
      margin={VIS_MARGIN}
      signal="control"
      fill="bottom"
      className="envelope-node__visualizer"
    />
  );
}

// Bare Knob: shape needs no learn or mod chrome.
function CurveKnob({ nodeId, paramId, value }: { nodeId: number; paramId: number; value: number }) {
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const [localValue, setLocalValue] = useState(value);
  const [dragging, setDragging] = useState(false);

  useEffect(() => {
    if (!dragging) setLocalValue(value);
  }, [value, dragging]);

  const handleChange = (v: number) => {
    setDragging(true);
    setLocalValue(v);
    setParamValueLive(nodeId, paramId, v);
  };
  const handleCommit = async (v: number) => {
    setLocalValue(v);
    await setParamValue(nodeId, paramId, v);
    setDragging(false);
  };
  const valueEdit = useNumericValueEdit(-1, 1, handleChange, handleCommit);
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, paramId, false));

  // Smaller dial: secondary to the time.
  return (
    <div
      className="device-node__param envelope-node__curve-knob"
      title="Curve shape — negative eases slow-then-fast, positive fast-then-slow, double-click for linear"
    >
      <span className="device-node__param-name">Curve</span>
      <div className="device-node__param-ctl">
      <Knob
        value={localValue}
        min={-1}
        max={1}
        size={22}
        arcOrigin={0}
        defaultValue={0}
        onChange={handleChange}
        onCommit={handleCommit}
        onRequestEdit={() => valueEdit.startEdit(localValue)}
        onToggleArrangement={() => void useGraphStore.getState().setParamInArrangement(nodeId, paramId, !isAutomated)}
        inArrangement={isAutomated}
      />
      </div>
      <KnobValueText edit={valueEdit} className="device-node__param-value">
        {formatSignedFixed(localValue, 2)}
      </KnobValueText>
    </div>
  );
}

function EnvelopeNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const tempo = useGraphStore((s) => s.tempo);

  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setParamValue = useGraphStore((s) => s.setParamValue);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const syncParam = byId(SYNC_ENABLED_PARAM_ID);
  const attackMsParam = byId(ATTACK_MS_PARAM_ID);
  const attackDivisionParam = byId(ATTACK_DIVISION_PARAM_ID);
  const attackModParam = byId(ATTACK_MOD_PARAM_ID);
  const decayMsParam = byId(DECAY_MS_PARAM_ID);
  const decayDivisionParam = byId(DECAY_DIVISION_PARAM_ID);
  const decayModParam = byId(DECAY_MOD_PARAM_ID);
  const sustainParam = byId(SUSTAIN_PARAM_ID);
  const sustainLogParam = byId(SUSTAIN_LOG_PARAM_ID);
  const releaseMsParam = byId(RELEASE_MS_PARAM_ID);
  const releaseDivisionParam = byId(RELEASE_DIVISION_PARAM_ID);
  const releaseModParam = byId(RELEASE_MOD_PARAM_ID);
  const attackCurveParam = byId(ATTACK_CURVE_PARAM_ID);
  const decayCurveParam = byId(DECAY_CURVE_PARAM_ID);
  const releaseCurveParam = byId(RELEASE_CURVE_PARAM_ID);
  const qualityParam = byId(QUALITY_PARAM_ID);
  const velocityParam = byId(VELOCITY_PARAM_ID);
  const synced = (syncParam?.value ?? 0) >= 0.5;

  // Synced stage lengths in ms, for the visualizer.
  const attackMs = resolveStageMs(synced, attackMsParam?.value ?? 10, attackDivisionParam?.value ?? 3, attackModParam?.value ?? 0, tempo);
  const decayMs = resolveStageMs(synced, decayMsParam?.value ?? 150, decayDivisionParam?.value ?? 3, decayModParam?.value ?? 0, tempo);
  const releaseMs = resolveStageMs(synced, releaseMsParam?.value ?? 300, releaseDivisionParam?.value ?? 3, releaseModParam?.value ?? 0, tempo);

  // One menu drives both Division and Mod params.
  const commitParam = async (targetParamId: number, v: number) => {
    setParamValueLive(nodeId, targetParamId, v);
    await setParamValue(nodeId, targetParamId, v);
  };

  const paramKnobProps = (p: ParamDescriptor) => ({
    nodeId,
    paramId: p.id,
    name: p.name,
    value: p.value,
    rangeStart: p.rangeStart,
    rangeEnd: p.rangeEnd,
    resetValue: p.resetValue,
    stepped: p.stepped,
    logarithmic: p.logarithmic,
    mappedControlPort: p.mappedControlPort,
    kind: "envelope",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  // Synced swaps the ms knob for a picker.
  const stageTime = (
    label: string,
    msParam: ParamDescriptor | undefined,
    divisionParam: ParamDescriptor | undefined,
    modParam: ParamDescriptor | undefined,
  ) => {
    if (!synced) return msParam && <ParamKnob {...paramKnobProps(msParam)} />;
    if (!divisionParam || !modParam) return null;
    return (
      <ParamCell
        name={label}
        corner={
          data.parentGroupId !== 0 ? (
            <GroupExposeButton
              nodeId={nodeId}
              paramId={divisionParam.id}
              exposedToGroup={!!divisionParam.exposedToGroup}
              className={`device-node__param-corner device-node__param-corner--left${divisionParam.exposedToGroup ? " device-node__param-corner--on" : ""}`}
            />
          ) : undefined
        }
      >
        <NoteLengthMenu
          divisionIndex={Math.round(divisionParam.value)}
          onDivisionChange={(v) => void commitParam(divisionParam.id, v)}
          modIndex={Math.round(modParam.value)}
          onModChange={(v) => void commitParam(modParam.id, v)}
        />
      </ParamCell>
    );
  };
  const curve = (curveParam: ParamDescriptor | undefined) =>
    curveParam && <CurveKnob nodeId={nodeId} paramId={curveParam.id} value={curveParam.value} />;

  return (
    <div className={`envelope-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="envelope-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Envelope" />
      </div>

      <div className="envelope-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="envelope-node__visualizer-wrap node-box__params">
        <EnvelopeVisualizer
          nodeId={nodeId}
          attackMs={attackMs}
          decayMs={decayMs}
          sustainLevel={sustainParam?.value ?? 0.7}
          releaseMs={releaseMs}
          attackCurve={attackCurveParam?.value ?? 0}
          decayCurve={decayCurveParam?.value ?? 0}
          releaseCurve={releaseCurveParam?.value ?? 0}
        />
      </div>

      {/* A, D, S, R, curves beneath, then options. */}
      <div className="envelope-node__params node-box__params">
        {stageTime("Attack", attackMsParam, attackDivisionParam, attackModParam)}
        {stageTime("Decay", decayMsParam, decayDivisionParam, decayModParam)}
        {sustainParam && <ParamKnob {...paramKnobProps(sustainParam)} />}
        {stageTime("Release", releaseMsParam, releaseDivisionParam, releaseModParam)}

        {curve(attackCurveParam)}
        {curve(decayCurveParam)}
        {/* Server keeps Sustain's p.logarithmic in step. */}
        {sustainLogParam && <ParamKnob {...paramKnobProps(sustainLogParam)} />}
        {curve(releaseCurveParam)}

        {velocityParam && <ParamKnob {...paramKnobProps(velocityParam)} />}
        {syncParam && <ParamKnob {...paramKnobProps(syncParam)} />}
        {/* Quality: Low smooths per block, High per sample. */}
        {qualityParam && <ParamKnob {...paramKnobProps(qualityParam)} />}
      </div>
    </div>
  );
}

export const EnvelopeNode = memo(EnvelopeNodeImpl);
