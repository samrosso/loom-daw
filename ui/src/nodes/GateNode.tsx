/**
 * The Gate node: a noise gate or downward expander (Mode select), with an
 * always-present Sidechain input like the Compressor's. Reuses
 * CompressorNode.tsx's GainReductionMeter over a wider 60 dB span, since a
 * closed gate reduces far more than a compressor does. GateProcessor's
 * readout rides the same compressorGainReduction channel.
 *
 * Ratio only means something in Expander mode and Hysteresis only in Gate
 * mode, so each is shown only in its own mode, the way FilterNode.tsx hides
 * Slope for the shelf/peak modes. A hidden param keeps its value and any
 * modulation routed onto it.
 *
 * Param ids are Source/Nodes/GateProcessor.h's, hand-synced.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { GainReductionMeter } from "@/nodes/CompressorNode";
import type { ParamDescriptor } from "@/types";

const THRESHOLD_PARAM_ID = 1;
const RANGE_PARAM_ID = 2;
const RATIO_PARAM_ID = 3;
const ATTACK_PARAM_ID = 4;
const HOLD_PARAM_ID = 5;
const RELEASE_PARAM_ID = 6;
const HYSTERESIS_PARAM_ID = 7;
const MODE_PARAM_ID = 8;

// GateProcessor::Mode's declaration order.
const MODE_EXPANDER = 1;

const GATE_GR_RANGE_DB = 60;

function GateNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const expander = Math.round(byId(MODE_PARAM_ID)?.value ?? 0) === MODE_EXPANDER;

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
        kind="gate"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
      />
    );

  return (
    <div className={`compressor-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="compressor-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={expander ? "Expander" : "Gate"} />
      </div>

      <div className="compressor-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="compressor-node__gr-meter">
        <GainReductionMeter nodeId={nodeId} rangeDb={GATE_GR_RANGE_DB} slotKind="gate.gr" />
      </div>

      <div className="compressor-node__params node-box__params">
        {knob(byId(MODE_PARAM_ID))}
        {knob(byId(THRESHOLD_PARAM_ID))}
        {knob(byId(RANGE_PARAM_ID))}
        {expander && knob(byId(RATIO_PARAM_ID))}
        {knob(byId(ATTACK_PARAM_ID))}
        {knob(byId(HOLD_PARAM_ID))}
        {knob(byId(RELEASE_PARAM_ID))}
        {!expander && knob(byId(HYSTERESIS_PARAM_ID))}
      </div>
    </div>
  );
}

export const GateNode = memo(GateNodeImpl);
