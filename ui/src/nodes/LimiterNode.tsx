/**
 * The Limiter node: a gain-reduction meter over Input Gain, Ceiling, Release
 * and a Lookahead select. Same shape as CompressorNode.tsx and reuses its
 * GainReductionMeter: LimiterProcessor's readout rides the same
 * compressorGainReduction channel (ProjectController::pollAllNodeState).
 *
 * Lookahead is stepped (whole ms, 0..10), so ParamKnob renders it as a
 * Select with DeviceNode.tsx's STEPPED_OPTION_LABELS["limiter"] labels.
 * Changing it changes the node's latency; see LimiterProcessor.h.
 *
 * Param ids are Source/Nodes/LimiterProcessor.h's, hand-synced.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { GainReductionMeter } from "@/nodes/CompressorNode";
import type { ParamDescriptor } from "@/types";

const INPUT_GAIN_PARAM_ID = 1;
const CEILING_PARAM_ID = 2;
const RELEASE_PARAM_ID = 3;
const LOOKAHEAD_PARAM_ID = 4;

function LimiterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);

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
        kind="limiter"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
      />
    );

  return (
    <div className={`compressor-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="compressor-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Limiter" />
      </div>

      <div className="compressor-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="compressor-node__gr-meter">
        <GainReductionMeter nodeId={nodeId} slotKind="limiter.gr" />
      </div>

      <div className="compressor-node__params node-box__params">
        {knob(byId(INPUT_GAIN_PARAM_ID))}
        {knob(byId(CEILING_PARAM_ID))}
        {knob(byId(RELEASE_PARAM_ID))}
        {knob(byId(LOOKAHEAD_PARAM_ID))}
      </div>
    </div>
  );
}

export const LimiterNode = memo(LimiterNodeImpl);
