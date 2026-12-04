/**
 * The LFO node — modulation system, bespoke component (not DeviceNode's
 * generic path) for two reasons Source/Nodes/LfoProcessor.h's own comment
 * explains on the backend side: a live waveform visualizer needs somewhere
 * to draw, and Rate needs to swap shape (a continuous Hz knob vs. a
 * continuous Bars.Beat.16th LengthField) depending on Sync — DeviceNode.tsx
 * has no notion of one param's visibility depending on another's live
 * value. Still reuses ParamKnob/PortRow directly for every knob control,
 * same as PluginDeviceNode.tsx's macro strip / SamplerNode.tsx already do —
 * the synced Rate is the one exception, rendered via DeviceNode.tsx's
 * shared SyncLengthRow (a LengthField, bypassing ParamKnob), the same row
 * CurveLfoNode.tsx and NoiseNode.tsx use.
 *
 * Param ids below are Source/Nodes/LfoProcessor.h's own constexpr ids,
 * hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useMemo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { NodeTitle, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const RATE_HZ_PARAM_ID = 1;
const WAVEFORM_PARAM_ID = 2;
const SYNC_ENABLED_PARAM_ID = 3;
const SYNC_DIVISION_PARAM_ID = 4;
const PHASE_OFFSET_PARAM_ID = 5;
// Output-stage attenuverter + DC bias — see Source/Nodes/LfoProcessor.h's
// "output amount/offset" DESIGN NOTE.
const AMOUNT_PARAM_ID = 6;
const OFFSET_PARAM_ID = 7;
// Source/Graph/GraphTypes.h kControlSourceQualityParamId — the Low/High
// per-sample-delivery select shared by every Control-rate modulation source.
const QUALITY_PARAM_ID = 500;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.preview;
const VIS_MARGIN = 3;   // keeps a full-amplitude square/triangle off the stroke edge

// Exact per-sample value at a given (already-wrapped-into-[0,1)) phase —
// mirrors LfoProcessor.cpp's own per-sample waveform switch formula exactly
// for Sine/Triangle/Square/Saw.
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

// Builds the drawn curve so it's the wave that translates when Phase is
// non-zero, not the playhead (see Source/Nodes/LfoProcessor.h's "phase
// offset" DESIGN NOTE): at each display position d (left to right, [0,1]
// across the visualizer's width), the drawn value is what the real audio
// output would be at that same running-phase moment, i.e.
// clamp(valueAtPhase(wrap(d + phaseOffset)) * amount + offset, -1, 1) —
// mirroring LfoProcessor.cpp's own output-stage jlimit exactly like the
// per-sample waveform switch is mirrored in valueAtPhase. The underlying
// phase readout driving the playhead below is untouched by any of these
// knobs, only this curve is. Dense uniform sampling (rather than exact
// per-waveform breakpoints, the pre-Phase-param approach) is what makes
// this simple: each sample is independently evaluated at its own
// already-shifted phase, so a discontinuity (Square's edge, Saw's wrap)
// just falls wherever it lands and draws as a steep near-vertical
// connecting segment — visually indistinguishable from a true vertical edge
// at this sample density and node size, with no separate breakpoint-
// shifting/path-splitting logic needed.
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
  // The LFO's raw running phase — unaffected by phaseOffset, see
  // waveformPath's own comment above. This is what keeps the playhead
  // tracking the underlying cycle position while the curve beneath it
  // translates instead.
  // Painted on the live overlay (it wakes ~30 times a second per LFO), not
  // moved through the DOM: the canvas below is static.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useVisualizerPlayhead(canvasRef, "lfoPhases", nodeId);
  // The curve only changes when one of its own knobs does.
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
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {syncParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={syncParam.id}
            name={syncParam.name}
            value={syncParam.value}
            rangeStart={syncParam.rangeStart}
            rangeEnd={syncParam.rangeEnd}
            resetValue={syncParam.resetValue}
            stepped={syncParam.stepped}
            logarithmic={syncParam.logarithmic}
            mappedControlPort={syncParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={syncParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {/* Rate: one control, two shapes — a continuous Hz knob free-running
            (ParamKnob), a continuous Bars.Beat.16th LengthField synced
            (bypassing ParamKnob entirely, same as MidiSwitch/AudioSwitch's
            own Grid control). Never both at once, so they read as the same
            control to the user even though they're different backend params
            (rateHzParamId vs. syncDivisionParamId) — see ProjectController::
            buildDescriptor's NodeKind::Lfo comment. */}
        {!synced && rateHzParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={rateHzParam.id}
            name={rateHzParam.name}
            value={rateHzParam.value}
            rangeStart={rateHzParam.rangeStart}
            rangeEnd={rateHzParam.rangeEnd}
            resetValue={rateHzParam.resetValue}
            stepped={rateHzParam.stepped}
            logarithmic={rateHzParam.logarithmic}
            mappedControlPort={rateHzParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={rateHzParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}
        {synced && syncDivisionParam && (
          <SyncLengthRow nodeId={nodeId} param={syncDivisionParam} canExposeToGroup={data.parentGroupId !== 0} />
        )}

        {/* Constant offset added to the running phase before it's turned
            into a waveform value - see Source/Nodes/LfoProcessor.h's "phase
            offset" DESIGN NOTE. The playhead above keeps tracking the raw
            running phase unaffected by this knob; dragging it instead
            translates the drawn waveform curve itself left/right beneath
            that playhead (see waveformPath's own comment in this file). */}
        {phaseOffsetParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={phaseOffsetParam.id}
            name={phaseOffsetParam.name}
            value={phaseOffsetParam.value}
            rangeStart={phaseOffsetParam.rangeStart}
            rangeEnd={phaseOffsetParam.rangeEnd}
            resetValue={phaseOffsetParam.resetValue}
            stepped={phaseOffsetParam.stepped}
            logarithmic={phaseOffsetParam.logarithmic}
            mappedControlPort={phaseOffsetParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={phaseOffsetParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {/* Output-stage attenuverter + DC bias applied to the waveform
            before it leaves the Mod Out port — value = clamp(wave * Amount +
            Offset, -1, 1). Amount 1 / Offset 0 is unchanged; Amount below 0
            inverts polarity. See Source/Nodes/LfoProcessor.h's "output
            amount/offset" DESIGN NOTE. Like Phase above, the playhead keeps
            tracking the raw running phase; these knobs reshape the drawn
            curve itself (see waveformPath's own comment in this file). */}
        {amountParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={amountParam.id}
            name={amountParam.name}
            value={amountParam.value}
            rangeStart={amountParam.rangeStart}
            rangeEnd={amountParam.rangeEnd}
            resetValue={amountParam.resetValue}
            stepped={amountParam.stepped}
            logarithmic={amountParam.logarithmic}
            mappedControlPort={amountParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={amountParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {offsetParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={offsetParam.id}
            name={offsetParam.name}
            value={offsetParam.value}
            rangeStart={offsetParam.rangeStart}
            rangeEnd={offsetParam.rangeEnd}
            resetValue={offsetParam.resetValue}
            stepped={offsetParam.stepped}
            logarithmic={offsetParam.logarithmic}
            mappedControlPort={offsetParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={offsetParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {/* Quality: Low (per-block, ~10ms smoothing when this drives a
            param) vs High (per-sample delivery straight into the target,
            no smoothing) — see Source/Graph/GraphTypes.h's
            kControlSourceQualityParamId. Renders as a checkbox (stepped,
            range 0..1). */}
        {qualityParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={qualityParam.id}
            name={qualityParam.name}
            value={qualityParam.value}
            rangeStart={qualityParam.rangeStart}
            rangeEnd={qualityParam.rangeEnd}
            resetValue={qualityParam.resetValue}
            stepped={qualityParam.stepped}
            logarithmic={qualityParam.logarithmic}
            mappedControlPort={qualityParam.mappedControlPort}
            kind="lfo"
            exposedToGroup={qualityParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}
      </div>
    </div>
  );
}

export const LfoNode = memo(LfoNodeImpl);
