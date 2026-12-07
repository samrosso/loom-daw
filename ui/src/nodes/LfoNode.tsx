/**
 * LFO node: live waveform visualizer.
 * Rate swaps between Hz knob and LengthField on Sync.
 * Param ids are hand-synced with LfoProcessor.h.
 */
import { memo, useMemo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { NodeTitle, ParamGroup, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import { ParamToggle } from "@/nodes/ParamChips";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

const RATE_HZ_PARAM_ID = 1;
const WAVEFORM_PARAM_ID = 2;
const SYNC_ENABLED_PARAM_ID = 3;
const SYNC_DIVISION_PARAM_ID = 4;
const PHASE_OFFSET_PARAM_ID = 5;
// See "output amount/offset" DESIGN NOTE in LfoProcessor.h.
const AMOUNT_PARAM_ID = 6;
const OFFSET_PARAM_ID = 7;
// GraphTypes.h kControlSourceQualityParamId.
const QUALITY_PARAM_ID = 500;

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.preview;
const VIS_MARGIN = 3;   // keeps full-amplitude waves off the stroke

// Mirrors LfoProcessor.cpp's waveform switch, phase in [0,1).
function valueAtPhase(waveform: number, phase: number): number {
  switch (waveform) {
    case 1: // Triangle
      return phase < 0.25 ? 4 * phase : phase < 0.75 ? 2 - 4 * phase : 4 * phase - 4;
    case 2: // Square
      return phase < 0.5 ? 1 : -1;
    case 3: // Saw
      return 2 * phase - 1;
    default: // Sine
      return Math.sin(2 * Math.PI * phase);
  }
}

const WAVEFORM_SAMPLES = 128;

// Phase shifts the drawn wave, not the playhead.
// Applies the output stage clamp like the backend.
// Dense sampling needs no breakpoint splitting.
function waveformPath(waveform: number, phaseOffset: number, amount: number, offset: number): string {
  const amp = VIS_HEIGHT / 2 - VIS_MARGIN;
  const mid = VIS_HEIGHT / 2;
  const points: string[] = [];
  for (let i = 0; i <= WAVEFORM_SAMPLES; i++) {
    const displayPhase = i / WAVEFORM_SAMPLES;
    let phase = displayPhase + phaseOffset;
    phase -= Math.floor(phase);
    const value = Math.max(-1, Math.min(1, valueAtPhase(waveform, phase) * amount + offset));
    const x = (displayPhase * VIS_WIDTH).toFixed(1);
    const y = (mid - value * amp).toFixed(1);
    points.push(`${i === 0 ? "M" : "L"}${x},${y}`);
  }
  return points.join(" ");
}

function LfoVisualizer({
  nodeId,
  waveform,
  phaseOffset,
  amount,
  offset,
}: {
  nodeId: number;
  waveform: number;
  phaseOffset: number;
  amount: number;
  offset: number;
}) {
  // Raw running phase, unaffected by phaseOffset.
  // Painted on the overlay, ~30 times a second.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useVisualizerPlayhead(canvasRef, "lfoPhases", nodeId);
  // Changes only with its own knobs.
  const curve = useMemo(
    () => waveformPath(waveform, phaseOffset, amount, offset),
    [waveform, phaseOffset, amount, offset]
  );

  return (
    <VizCurvePreview
      ref={canvasRef}
      d={curve}
      viewW={VIS_WIDTH}
      viewH={VIS_HEIGHT}
      margin={VIS_MARGIN}
      signal="control"
      fill="mid"
      className="lfo-node__visualizer"
    />
  );
}

function LfoNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const waveformParam = byId(WAVEFORM_PARAM_ID);
  const syncParam = byId(SYNC_ENABLED_PARAM_ID);
  const rateHzParam = byId(RATE_HZ_PARAM_ID);
  const syncDivisionParam = byId(SYNC_DIVISION_PARAM_ID);
  const phaseOffsetParam = byId(PHASE_OFFSET_PARAM_ID);
  const amountParam = byId(AMOUNT_PARAM_ID);
  const offsetParam = byId(OFFSET_PARAM_ID);
  const qualityParam = byId(QUALITY_PARAM_ID);
  const synced = (syncParam?.value ?? 0) >= 0.5;

  const knob = (p: ParamDescriptor | undefined) =>
    p && (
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
        kind="lfo"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
      />
    );

  return (
    <div className={`lfo-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="lfo-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="LFO" />
      </div>

      <div className="lfo-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="lfo-node__visualizer-wrap node-box__params">
        <LfoVisualizer
          nodeId={nodeId}
          waveform={waveformParam?.value ?? 0}
          phaseOffset={phaseOffsetParam?.value ?? 0}
          amount={amountParam?.value ?? 1}
          offset={offsetParam?.value ?? 0}
        />
      </div>

      <div className="lfo-node__params node-box__params">
        {waveformParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={waveformParam.id}
            name={waveformParam.name}
            value={waveformParam.value}
            rangeStart={waveformParam.rangeStart}
            rangeEnd={waveformParam.rangeEnd}
            resetValue={waveformParam.resetValue}
            stepped={waveformParam.stepped}
            logarithmic={waveformParam.logarithmic}
            mappedControlPort={waveformParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={waveformParam.exposedToGroup}
            span="full"
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        <ParamGroup title="Rate" extra={syncParam && <ParamToggle nodeId={nodeId} param={syncParam} label="Sync" />}>
          {/* Rate: Hz knob free, LengthField when synced. */}
          {!synced && knob(rateHzParam)}
          {synced && syncDivisionParam && (
            <SyncLengthRow nodeId={nodeId} param={syncDivisionParam} canExposeToGroup={data.parentGroupId !== 0} />
          )}
          {/* Phase shifts the curve, not the playhead. */}
          {knob(phaseOffsetParam)}
        </ParamGroup>

        <ParamGroup title="Output">
          {/* Output stage: clamp(wave * Amount + Offset).
              Negative Amount inverts. */}
          {knob(amountParam)}
          {knob(offsetParam)}
          {/* Quality: Low smooths per block, High per sample. */}
          {knob(qualityParam)}
        </ParamGroup>
      </div>
    </div>
  );
}

export const LfoNode = memo(LfoNodeImpl);
