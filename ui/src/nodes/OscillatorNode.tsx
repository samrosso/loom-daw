/**
 * The Oscillator node — bespoke component (not DeviceNode's generic path).
 * OscillatorProcessor.h exposes 34 params, more than any other plain-device
 * NodeKind. This groups them by what a sound designer is actually reaching
 * for (Tone, Unison, Tune, Envelope, Output), with the overhaul's Layers
 * (Osc B, Sub) and Voice (mode, glide, bend) behind Show chips, via the same
 * grid-template-columns shape SamplerNode.tsx's own Mix/Playback/Envelope
 * grouping already established — reuses ParamKnob/PortRow/NodeTitle
 * directly, only the layout is bespoke.
 *
 * Param ids below are Source/Nodes/OscillatorProcessor.h's own constexpr
 * ids, hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts
 * gotcha).
 */
import { memo } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import {
  CollapsibleParamGroup,
  NodeTitle,
  ParamGroup,
  ParamGroupToggle,
  ParamKnob,
  ParamSide,
  PortRow,
} from "@/nodes/DeviceNode";
import { curvePathD } from "@/nodes/curveLfoShared";
import { DEFAULT_OSC_WAVEFORM } from "@/nodes/OscillatorWaveformEditor";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import type { CurveLfoPoint, ParamDescriptor, PortDescriptor } from "@/types";

// OscillatorProcessor.h's Waveform enum. Custom is the last value, the only
// one with a drawable shape; Square is the only one Pulse Width shapes.
const WAVEFORM_SQUARE = 2;
const WAVEFORM_CUSTOM = 5;

const WAVE_VIS_WIDTH = 176;
const WAVE_VIS_HEIGHT = VIZ_HEIGHT.preview;
const WAVE_VIS_MARGIN = 3; // matches CurveLfoNode.tsx's own VIS_MARGIN

function CustomWaveformPreview({ points }: { points: CurveLfoPoint[] }) {
  return (
    <VizCurvePreview
      d={curvePathD(points, WAVE_VIS_WIDTH, WAVE_VIS_HEIGHT, WAVE_VIS_MARGIN)}
      viewW={WAVE_VIS_WIDTH}
      viewH={WAVE_VIS_HEIGHT}
      margin={WAVE_VIS_MARGIN}
      signal="audio"
      fill="mid"
    />
  );
}

const GAIN_PARAM_ID = 1;
const WAVEFORM_PARAM_ID = 2;
const COARSE_TUNE_PARAM_ID = 3;
const FINE_TUNE_PARAM_ID = 4;
const PULSE_WIDTH_PARAM_ID = 5;
const UNISON_VOICES_PARAM_ID = 6;
const UNISON_DETUNE_PARAM_ID = 7;
const ATTACK_PARAM_ID = 8;
const DECAY_PARAM_ID = 9;
const SUSTAIN_PARAM_ID = 10;
const RELEASE_PARAM_ID = 11;
const PAN_PARAM_ID = 12;
const FM_AMOUNT_PARAM_ID = 13;
const PHASE_PARAM_ID = 14;
const RESET_PHASE_PARAM_ID = 15;
const ALWAYS_ON_PARAM_ID = 16;
// The overhaul's params, appended from 17.
const VOICE_MODE_PARAM_ID = 17;
const GLIDE_PARAM_ID = 18;
const GLIDE_MODE_PARAM_ID = 19;
const POLYPHONY_PARAM_ID = 20;
const VELOCITY_AMOUNT_PARAM_ID = 21;
const BEND_RANGE_PARAM_ID = 22;
const UNISON_SPREAD_PARAM_ID = 23;
const UNISON_BLEND_PARAM_ID = 24;
const DETUNE_CURVE_PARAM_ID = 25;
const DRIFT_PARAM_ID = 26;
const B_WAVEFORM_PARAM_ID = 27;
const B_COARSE_PARAM_ID = 28;
const B_FINE_PARAM_ID = 29;
const AB_MIX_PARAM_ID = 30;
const RING_PARAM_ID = 31;
const SUB_LEVEL_PARAM_ID = 32;
const SUB_SHAPE_PARAM_ID = 33;
const SUB_OCTAVE_PARAM_ID = 34;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function OscillatorNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const waveformParam = byId(WAVEFORM_PARAM_ID);
  const waveformValue = Math.round(waveformParam?.value ?? 0);
  const isCustomWaveform = waveformValue === WAVEFORM_CUSTOM;
  const isSquareWaveform = waveformValue === WAVEFORM_SQUARE;
  const customWaveformPoints =
    data.oscillatorWaveform && data.oscillatorWaveform.length > 0
      ? data.oscillatorWaveform
      : DEFAULT_OSC_WAVEFORM;
  const alwaysOnParam = byId(ALWAYS_ON_PARAM_ID);
  const isAlwaysOn = (alwaysOnParam?.value ?? 0) >= 0.5;
  const isPoly = Math.round(byId(VOICE_MODE_PARAM_ID)?.value ?? 0) === 0;
  const isGlideOff = (byId(GLIDE_PARAM_ID)?.value ?? 0) <= 0;
  const isUnisonSingle = Math.round(byId(UNISON_VOICES_PARAM_ID)?.value ?? 1) <= 1;
  const isSubSilent = (byId(SUB_LEVEL_PARAM_ID)?.value ?? -60) <= (byId(SUB_LEVEL_PARAM_ID)?.rangeStart ?? -60);
  const isBSilent = (byId(AB_MIX_PARAM_ID)?.value ?? 0) <= 0 && (byId(RING_PARAM_ID)?.value ?? 0) <= 0;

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
    kind: "oscillator",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  // One knob per id, skipped when an old project's descriptor lacks it.
  const knob = (paramId: number, disabled?: boolean) => {
    const p = byId(paramId);
    return p ? <ParamKnob key={paramId} {...paramKnobProps(p)} disabled={disabled} /> : null;
  };

  return (
    <div className={`oscillator-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="oscillator-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Oscillator" />
      </div>

      <div className="oscillator-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="oscillator-node__params node-box__params">
        <ParamGroup title="Tone">
          {knob(WAVEFORM_PARAM_ID)}
          {knob(PULSE_WIDTH_PARAM_ID, !isSquareWaveform)}
          {knob(FM_AMOUNT_PARAM_ID)}
          {isCustomWaveform && (
            <div className="oscillator-node__custom-waveform">
              <CustomWaveformPreview points={customWaveformPoints} />
              <button
                type="button"
                onClick={() => openNodeEditor(nodeId, "oscillator")}
                className={chipButtonClass("neutral", "oscillator-node__edit-button")}
                title="Draw the Custom waveform"
              >
                Edit
              </button>
            </div>
          )}
        </ParamGroup>

        {/* Spread, Blend and Curve only shape a stack of 2 or more. */}
        <ParamGroup title="Unison" cols={3}>
          {knob(UNISON_VOICES_PARAM_ID)}
          {knob(UNISON_DETUNE_PARAM_ID, isUnisonSingle)}
          {knob(UNISON_SPREAD_PARAM_ID, isUnisonSingle)}
          {knob(UNISON_BLEND_PARAM_ID, isUnisonSingle)}
          {knob(DETUNE_CURVE_PARAM_ID, isUnisonSingle)}
          {knob(DRIFT_PARAM_ID)}
        </ParamGroup>

        <ParamGroup title="Tune">
          {knob(COARSE_TUNE_PARAM_ID)}
          {knob(FINE_TUNE_PARAM_ID)}
          {knob(PHASE_PARAM_ID)}
          {knob(RESET_PHASE_PARAM_ID)}
        </ParamGroup>

        {/* Always On sits in the Envelope title: while on, the envelope is
            bypassed, so its knobs dim. */}
        <ParamGroup
          title="Envelope"
          off={isAlwaysOn}
          extra={alwaysOnParam && <ParamGroupToggle nodeId={nodeId} param={alwaysOnParam} label="Always On" />}
        >
          {knob(ATTACK_PARAM_ID, isAlwaysOn)}
          {knob(DECAY_PARAM_ID, isAlwaysOn)}
          {knob(SUSTAIN_PARAM_ID, isAlwaysOn)}
          {knob(RELEASE_PARAM_ID, isAlwaysOn)}
        </ParamGroup>

        {/* Osc B and the Sub stay behind a chip: most patches never use
            them, and A/B Mix 0 with Ring 0 keeps B silent. */}
        <CollapsibleParamGroup nodeId={nodeId} title="Layers">
          {knob(B_WAVEFORM_PARAM_ID)}
          {knob(AB_MIX_PARAM_ID)}
          {knob(B_COARSE_PARAM_ID, isBSilent)}
          {knob(B_FINE_PARAM_ID, isBSilent)}
          {knob(RING_PARAM_ID)}
          {knob(SUB_LEVEL_PARAM_ID)}
          {knob(SUB_SHAPE_PARAM_ID, isSubSilent)}
          {knob(SUB_OCTAVE_PARAM_ID, isSubSilent)}
        </CollapsibleParamGroup>

        <CollapsibleParamGroup nodeId={nodeId} title="Voice" cols={3}>
          {knob(VOICE_MODE_PARAM_ID)}
          {knob(POLYPHONY_PARAM_ID, !isPoly)}
          {knob(VELOCITY_AMOUNT_PARAM_ID)}
          {knob(GLIDE_PARAM_ID)}
          {knob(GLIDE_MODE_PARAM_ID, isGlideOff)}
          {knob(BEND_RANGE_PARAM_ID)}
        </CollapsibleParamGroup>

        <ParamSide>
          <ParamGroup title="Output">
            {knob(GAIN_PARAM_ID)}
            {knob(PAN_PARAM_ID)}
          </ParamGroup>
        </ParamSide>
      </div>
    </div>
  );
}

export const OscillatorNode = memo(OscillatorNodeImpl);
