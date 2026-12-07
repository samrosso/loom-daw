/**
 * Oscillator node: its many params grouped by use.
 * Layers and Voice hide behind Show chips.
 * Param ids are hand-synced with OscillatorProcessor.h.
 */
import { memo } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { ParamToggle } from "@/nodes/ParamChips";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import {
  CollapsibleParamGroup,
  NodeTitle,
  ParamGroup,
  ParamKnob,
  ParamSide,
  PortRow,
} from "@/nodes/DeviceNode";
import { curvePathD } from "@/nodes/curveLfoShared";
import { DEFAULT_OSC_WAVEFORM } from "@/nodes/OscillatorWaveformEditor";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { portsByDirection } from "@/lib/ports";
import type { CurveLfoPoint, ParamDescriptor } from "@/types";

// Waveform enum. Only Square uses Pulse Width.
const WAVEFORM_SQUARE = 2;
const WAVEFORM_CUSTOM = 5;

const WAVE_VIS_WIDTH = 176;
const WAVE_VIS_HEIGHT = VIZ_HEIGHT.preview;
const WAVE_VIS_MARGIN = 3; // matches CurveLfoNode.tsx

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
// Params appended from 17.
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

  // Skipped when old descriptors lack it.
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

      <div className="oscillator-node__body node-box__params">
        <div className="oscillator-node__col">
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
                  className={chipButtonClass("action", "oscillator-node__edit-button")}
                  title="Draw the Custom waveform"
                >
                  Edit
                </button>
              </div>
            )}
          </ParamGroup>

          <ParamGroup title="Tune">
            {knob(COARSE_TUNE_PARAM_ID)}
            {knob(FINE_TUNE_PARAM_ID)}
            {knob(PHASE_PARAM_ID)}
            {knob(RESET_PHASE_PARAM_ID)}
          </ParamGroup>

          {/* Always On bypasses the envelope, dimming knobs. */}
          <ParamGroup
            title="Envelope"
            off={isAlwaysOn}
            extra={alwaysOnParam && <ParamToggle nodeId={nodeId} param={alwaysOnParam} label="Always On" />}
          >
            {knob(ATTACK_PARAM_ID, isAlwaysOn)}
            {knob(DECAY_PARAM_ID, isAlwaysOn)}
            {knob(SUSTAIN_PARAM_ID, isAlwaysOn)}
            {knob(RELEASE_PARAM_ID, isAlwaysOn)}
          </ParamGroup>
        </div>

        <div className="oscillator-node__col">
          {/* These shape only stacks of 2+. */}
          <ParamGroup title="Unison">
            {knob(UNISON_VOICES_PARAM_ID)}
            {knob(UNISON_DETUNE_PARAM_ID, isUnisonSingle)}
            {knob(UNISON_SPREAD_PARAM_ID, isUnisonSingle)}
            {knob(UNISON_BLEND_PARAM_ID, isUnisonSingle)}
            {knob(DETUNE_CURVE_PARAM_ID, isUnisonSingle)}
            {knob(DRIFT_PARAM_ID)}
          </ParamGroup>

          <ParamSide>
            <ParamGroup title="Output">
              {knob(GAIN_PARAM_ID)}
              {knob(PAN_PARAM_ID)}
            </ParamGroup>
          </ParamSide>

          {/* Rarely used; A/B Mix 0 keeps B silent. */}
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

          <CollapsibleParamGroup nodeId={nodeId} title="Voice">
            {knob(VOICE_MODE_PARAM_ID)}
            {knob(POLYPHONY_PARAM_ID, !isPoly)}
            {knob(VELOCITY_AMOUNT_PARAM_ID)}
            {knob(GLIDE_PARAM_ID)}
            {knob(GLIDE_MODE_PARAM_ID, isGlideOff)}
            {knob(BEND_RANGE_PARAM_ID)}
          </CollapsibleParamGroup>
        </div>
      </div>
    </div>
  );
}

export const OscillatorNode = memo(OscillatorNodeImpl);
