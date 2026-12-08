/**
 * Oscillator node on the tabbed shell.
 * The side shows the current waveform and output.
 * Param ids are hand-synced with OscillatorProcessor.h.
 */
import { memo, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { ParamSwitch } from "@/nodes/ParamChips";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { curvePathD } from "@/nodes/curveLfoShared";
import { DEFAULT_OSC_WAVEFORM } from "@/nodes/OscillatorWaveformEditor";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

// Waveform enum. Only Square uses Pulse Width.
const WAVEFORM_TRIANGLE = 1;
const WAVEFORM_SQUARE = 2;
const WAVEFORM_SAW = 3;
const WAVEFORM_NOISE = 4;
const WAVEFORM_CUSTOM = 5;

const WAVE_VIS_WIDTH = 176;
const WAVE_VIS_HEIGHT = VIZ_HEIGHT.preview;
const WAVE_VIS_MARGIN = 3; // matches CurveLfoNode.tsx
const SINE_STEPS = 48;
const NOISE_STEPS = 64;

// Fixed values, so Noise never flickers between renders.
const NOISE_VALUES = Array.from({ length: NOISE_STEPS + 1 }, (_, i) => {
  const s = Math.sin(i * 12.9898) * 43758.5453;
  return 2 * (s - Math.floor(s)) - 1;
});

// One cycle, mirroring renderWaveform() in OscillatorProcessor.cpp.
function builtinWavePathD(wave: number, pulseWidth: number): string {
  const amp = WAVE_VIS_HEIGHT / 2 - WAVE_VIS_MARGIN;
  const pt = (phase: number, v: number) =>
    `${(phase * WAVE_VIS_WIDTH).toFixed(1)},${(WAVE_VIS_HEIGHT / 2 - v * amp).toFixed(1)}`;
  const path = (points: string[]) => `M${points.join(" L")}`;
  switch (wave) {
    case WAVEFORM_TRIANGLE:
      return path([pt(0, 0), pt(0.25, 1), pt(0.75, -1), pt(1, 0)]);
    case WAVEFORM_SQUARE: {
      const w = Math.min(0.99, Math.max(0.01, pulseWidth));
      return path([pt(0, 1), pt(w, 1), pt(w, -1), pt(1, -1)]);
    }
    case WAVEFORM_SAW:
      return path([pt(0, -1), pt(1, 1)]);
    case WAVEFORM_NOISE:
      return path(NOISE_VALUES.map((v, i) => pt(i / NOISE_STEPS, v)));
    default:
      return path(Array.from({ length: SINE_STEPS + 1 }, (_, i) => pt(i / SINE_STEPS, Math.sin((2 * Math.PI * i) / SINE_STEPS))));
  }
}

function WaveformPreview({ d }: { d: string }) {
  return (
    <VizCurvePreview
      d={d}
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

type TabId = "tone" | "env" | "unison" | "b" | "sub" | "voice";
const TAB_PARAMS: readonly (readonly number[])[] = [
  [COARSE_TUNE_PARAM_ID, FINE_TUNE_PARAM_ID, PULSE_WIDTH_PARAM_ID, FM_AMOUNT_PARAM_ID, PHASE_PARAM_ID, RESET_PHASE_PARAM_ID],
  [ATTACK_PARAM_ID, DECAY_PARAM_ID, SUSTAIN_PARAM_ID, RELEASE_PARAM_ID, ALWAYS_ON_PARAM_ID],
  [UNISON_VOICES_PARAM_ID, UNISON_DETUNE_PARAM_ID, UNISON_SPREAD_PARAM_ID, UNISON_BLEND_PARAM_ID, DETUNE_CURVE_PARAM_ID, DRIFT_PARAM_ID],
  [B_WAVEFORM_PARAM_ID, AB_MIX_PARAM_ID, RING_PARAM_ID, B_COARSE_PARAM_ID, B_FINE_PARAM_ID],
  [SUB_LEVEL_PARAM_ID, SUB_SHAPE_PARAM_ID, SUB_OCTAVE_PARAM_ID],
  [VOICE_MODE_PARAM_ID, POLYPHONY_PARAM_ID, VELOCITY_AMOUNT_PARAM_ID, GLIDE_PARAM_ID, GLIDE_MODE_PARAM_ID, BEND_RANGE_PARAM_ID],
];

// Session-only, like Drum Synth's tabs.
const openTabs = new Map<number, TabId>();

function OscillatorNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const [tab, setTab] = useState<TabId>(() => openTabs.get(nodeId) ?? "tone");
  const chooseTab = (next: TabId) => {
    openTabs.set(nodeId, next);
    setTab(next);
  };
  const marks = useTabMarks(nodeId, data.params, TAB_PARAMS);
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

      <div className="tabbed-node__body node-box__params">
        <div className="tabbed-node__side">
          {knob(WAVEFORM_PARAM_ID)}
          <WaveformPreview
            d={
              isCustomWaveform
                ? curvePathD(customWaveformPoints, WAVE_VIS_WIDTH, WAVE_VIS_HEIGHT, WAVE_VIS_MARGIN)
                : builtinWavePathD(waveformValue, byId(PULSE_WIDTH_PARAM_ID)?.value ?? 0.5)
            }
          />
          {/* Always shown, so picking Custom never resizes the node. */}
          <button
            type="button"
            onClick={() => openNodeEditor(nodeId, "oscillator")}
            className={chipButtonClass("action")}
            disabled={!isCustomWaveform}
            title={isCustomWaveform ? "Draw the Custom waveform" : "Pick Custom to draw your own waveform"}
          >
            Edit
          </button>
          <div className="param-grid tabbed-node__side-knobs">
            {knob(GAIN_PARAM_ID)}
            {knob(PAN_PARAM_ID)}
          </div>
        </div>

        <div className="tabbed-node__main">
          <TabStrip
            size="node"
            tabs={[
              { id: "tone", label: "Tone", title: "Tune, pulse width, FM and phase", mark: marks[0] },
              { id: "env", label: "Env", title: "Amp envelope", mark: marks[1] },
              { id: "unison", label: "Unison", title: "Unison stack", mark: marks[2] },
              { id: "b", label: "Osc B", title: "Second oscillator and ring", mark: marks[3] },
              { id: "sub", label: "Sub", title: "Sub oscillator", mark: marks[4] },
              { id: "voice", label: "Voice", title: "Poly, glide, velocity and bend", mark: marks[5] },
            ]}
            value={tab}
            onChange={chooseTab}
          />
          <div key={tab} className="tabbed-node__panel param-grid" role="tabpanel">
            {tab === "tone" && (
              <>
                {knob(COARSE_TUNE_PARAM_ID)}
                {knob(FINE_TUNE_PARAM_ID)}
                {knob(PULSE_WIDTH_PARAM_ID, !isSquareWaveform)}
                {knob(FM_AMOUNT_PARAM_ID)}
                {knob(PHASE_PARAM_ID)}
                {knob(RESET_PHASE_PARAM_ID)}
              </>
            )}
            {tab === "env" && (
              <>
                {knob(ATTACK_PARAM_ID, isAlwaysOn)}
                {knob(DECAY_PARAM_ID, isAlwaysOn)}
                {knob(SUSTAIN_PARAM_ID, isAlwaysOn)}
                {knob(RELEASE_PARAM_ID, isAlwaysOn)}
                {alwaysOnParam && (
                  <ParamSwitch nodeId={nodeId} param={alwaysOnParam} title="Bypass the envelope: sound without notes" />
                )}
              </>
            )}
            {tab === "unison" && (
              <>
                {knob(UNISON_VOICES_PARAM_ID)}
                {knob(UNISON_DETUNE_PARAM_ID, isUnisonSingle)}
                {knob(UNISON_SPREAD_PARAM_ID, isUnisonSingle)}
                {knob(UNISON_BLEND_PARAM_ID, isUnisonSingle)}
                {knob(DETUNE_CURVE_PARAM_ID, isUnisonSingle)}
                {knob(DRIFT_PARAM_ID)}
              </>
            )}
            {tab === "b" && (
              <>
                {knob(B_WAVEFORM_PARAM_ID)}
                {knob(AB_MIX_PARAM_ID)}
                {knob(RING_PARAM_ID)}
                {knob(B_COARSE_PARAM_ID, isBSilent)}
                {knob(B_FINE_PARAM_ID, isBSilent)}
              </>
            )}
            {tab === "sub" && (
              <>
                {knob(SUB_LEVEL_PARAM_ID)}
                {knob(SUB_SHAPE_PARAM_ID, isSubSilent)}
                {knob(SUB_OCTAVE_PARAM_ID, isSubSilent)}
              </>
            )}
            {tab === "voice" && (
              <>
                {knob(VOICE_MODE_PARAM_ID)}
                {knob(POLYPHONY_PARAM_ID, !isPoly)}
                {knob(VELOCITY_AMOUNT_PARAM_ID)}
                {knob(GLIDE_PARAM_ID)}
                {knob(GLIDE_MODE_PARAM_ID, isGlideOff)}
                {knob(BEND_RANGE_PARAM_ID)}
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}

export const OscillatorNode = memo(OscillatorNodeImpl);
