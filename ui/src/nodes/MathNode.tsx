/**
 * Math: 2 to 8 Control inputs, one Op, Scale, Offset.
 * Only the highest input is removed, so none renumber.
 * Each knob holds a constant; cables add to it.
 * Input ports are fixed, so "mod" is hidden.
 */
import { memo } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow, type CellSpan } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor } from "@/types";
import {
  MAX_INPUTS,
  MIN_INPUTS,
  OFFSET_PARAM_ID,
  OP_HINTS,
  OP_PARAM_ID,
  QUALITY_PARAM_ID,
  QUANTIZE_OP,
  SAMPLE_AND_HOLD_OP,
  SCALE_PARAM_ID,
  STEPS_PARAM_ID,
  isInputParamId,
} from "@/nodes/mathShared";

function MathKnob({
  nodeId,
  param,
  disabled,
  fixedModInput,
  canExposeToGroup,
  layout,
  span,
}: {
  nodeId: number;
  param: ParamDescriptor;
  disabled?: boolean;
  fixedModInput?: boolean;
  canExposeToGroup: boolean;
  layout?: "cell" | "row";
  span?: CellSpan;
}) {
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
      kind="math"
      exposedToGroup={param.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
      disabled={disabled}
      fixedModInput={fixedModInput}
      layout={layout}
      span={span}
    />
  );
}

function MathNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const addMathInput = useGraphStore((s) => s.addMathInput);
  const removeMathInput = useGraphStore((s) => s.removeMathInput);
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const inputs = data.params.filter((p) => isInputParamId(p.id)).sort((a, b) => a.id - b.id);
  const opParam = byId(OP_PARAM_ID);
  const scaleParam = byId(SCALE_PARAM_ID);
  const offsetParam = byId(OFFSET_PARAM_ID);
  const stepsParam = byId(STEPS_PARAM_ID);
  const qualityParam = byId(QUALITY_PARAM_ID);
  const op = Math.round(opParam?.value ?? 0);

  const inputPortIds = new Set(inputs.map((p) => p.mappedControlPort));
  const otherInPorts = data.ports.filter((p) => p.direction === "in" && !inputPortIds.has(p.id));
  const outPorts = data.ports.filter((p) => p.direction === "out");

  return (
    <div className={`math-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Math" />
      </div>

      <div className="node-box__ports">
        <div>{otherInPorts.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outPorts.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="node-box__params">
        {opParam && <MathKnob nodeId={nodeId} param={opParam} canExposeToGroup={canExposeToGroup} span="full" />}
        <div className="math-node__hint">{OP_HINTS[op] ?? ""}</div>
      </div>

      <div className="math-node__inputs node-list">
        {inputs.map((param, i) => (
          <div key={param.id} className="math-node__input-row node-list__row">
            {param.mappedControlPort !== undefined && !isOverview && (
              <Handle
                id={String(param.mappedControlPort)}
                type="target"
                position={Position.Left}
                data-port-kind="control"
                className="math-node__handle port-handle"
                style={{ "--port-color": PORT_COLORS.control } as React.CSSProperties}
              />
            )}
            <MathKnob
              nodeId={nodeId}
              param={param}
              // Sample & Hold reads only In 1, In 2.
              disabled={op === SAMPLE_AND_HOLD_OP && param.id > 2}
              fixedModInput
              canExposeToGroup={canExposeToGroup}
              layout="row"
            />
            {/* Inputs are positional: only the last one can go. */}
            {!isOverview && i === inputs.length - 1 && inputs.length > MIN_INPUTS && (
              <button
                type="button"
                onClick={() => void removeMathInput(nodeId)}
                className={chipButtonClass("neutral")}
                title={`Remove In ${inputs.length} and its cable`}
              >
                ✕
              </button>
            )}
          </div>
        ))}
      </div>

      {/* Port changes are structural, so hidden in Overview. */}
      {!isOverview && (
        <div className="math-node__footer node-box__params">
          <button
            type="button"
            onClick={() => void addMathInput(nodeId)}
            disabled={inputs.length >= MAX_INPUTS}
            className={ADD_ROW_BUTTON_CLASS}
            title={inputs.length >= MAX_INPUTS ? `A Math node holds at most ${MAX_INPUTS} inputs` : "Add an input"}
          >
            + Add Input{inputs.length >= MAX_INPUTS ? ` (${MAX_INPUTS} max)` : ""}
          </button>
        </div>
      )}

      <div className="node-box__params">
        {op === QUANTIZE_OP && stepsParam && (
          <MathKnob nodeId={nodeId} param={stepsParam} canExposeToGroup={canExposeToGroup} />
        )}
        {scaleParam && <MathKnob nodeId={nodeId} param={scaleParam} canExposeToGroup={canExposeToGroup} />}
        {offsetParam && <MathKnob nodeId={nodeId} param={offsetParam} canExposeToGroup={canExposeToGroup} />}
        {/* Quality: Low/High delivery, as every Control source. */}
        {qualityParam && <MathKnob nodeId={nodeId} param={qualityParam} canExposeToGroup={canExposeToGroup} />}
      </div>
    </div>
  );
}

export const MathNode = memo(MathNodeImpl);
