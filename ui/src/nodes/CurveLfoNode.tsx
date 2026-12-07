/**
 * Custom Curve node. Editing happens in CurveLfoEditor.tsx.
 * Param ids are hand-synced with CurveLfoProcessor.h.
 */
import { memo, useMemo, useRef } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { NodeTitle, ParamGroup, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import { ParamToggle } from "@/nodes/ParamChips";
import {
  curvePathD,
  DEFAULT_CURVE,
  isIdentityStage,
  outputPathD,
  type CurveOutputStage,
} from "@/nodes/curveLfoShared";
import {
  AMOUNT_PARAM_ID,
  DELAY_BEATS_PARAM_ID,
  DELAY_MS_PARAM_ID,
  OFFSET_PARAM_ID,
  ONE_SHOT_PARAM_ID,
  outputStageOf,
  PHASE_OFFSET_PARAM_ID,
  RATE_HZ_PARAM_ID,
  RISE_BEATS_PARAM_ID,
  RISE_MS_PARAM_ID,
  SLEW_MS_PARAM_ID,
  SYNC_DIVISION_PARAM_ID,
  SYNC_ENABLED_PARAM_ID,
  UNIPOLAR_PARAM_ID,
} from "@/nodes/curveLfoParams";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";
// GraphTypes.h kControlSourceQualityParamId, Low or High delivery.
const QUALITY_PARAM_ID = 500;

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.preview;
const VIS_MARGIN = 3; // matches LfoNode.tsx

function CurveLfoVisualizer({
  nodeId,
  points,
  oneShot,
  stage,
}: {
  nodeId: number;
  points: typeof DEFAULT_CURVE;
  oneShot: boolean;
  stage: CurveOutputStage;
}) {
  // Playhead paints on the overlay; canvas stays static.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useVisualizerPlayhead(canvasRef, "curveLfoPhases", nodeId);
  // Preview shows output with Amount, Offset and Unipolar.
  // Sampled only then; the plain path is cheaper.
  const { unipolar, amount, offset } = stage;
  const curve = useMemo(() => {
    const s = { unipolar, amount, offset };
    return isIdentityStage(s)
      ? curvePathD(points, VIS_WIDTH, VIS_HEIGHT, VIS_MARGIN, oneShot)
      : outputPathD(points, VIS_WIDTH, VIS_HEIGHT, VIS_MARGIN, oneShot, s);
  }, [points, oneShot, unipolar, amount, offset]);

  return (
    <VizCurvePreview
      ref={canvasRef}
      d={curve}
      viewW={VIS_WIDTH}
      viewH={VIS_HEIGHT}
      margin={VIS_MARGIN}
      signal="control"
      fill="mid"
      className="curve-lfo-node__visualizer"
    />
  );
}

function CurveLfoNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const points = data.curvePoints && data.curvePoints.length > 0 ? data.curvePoints : DEFAULT_CURVE;
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const syncParam = byId(SYNC_ENABLED_PARAM_ID);
  const synced = (syncParam?.value ?? 0) >= 0.5;
  const oneShotParam = byId(ONE_SHOT_PARAM_ID);
  const oneShot = (oneShotParam?.value ?? 0) >= 0.5;
  const stage = outputStageOf(data.params);

  const knob = (param: ParamDescriptor | undefined) =>
    param && (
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
        kind="curveLfo"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  // Sync picks the Hz or beats param, never both.
  const timed = (freeId: number, syncedId: number, min?: number) => {
    if (!synced) return knob(byId(freeId));
    const param = byId(syncedId);
    return param && <SyncLengthRow nodeId={nodeId} param={param} canExposeToGroup={canExposeToGroup} min={min} />;
  };

  return (
    <div className={`curve-lfo-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="curve-lfo-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Custom Curve" />
        <button
          type="button"
          onClick={() => openNodeEditor(nodeId, "curveLfo")}
          className={chipButtonClass("action", "curve-lfo-node__edit-button")}
          title="Open the curve editor"
        >
          Edit
        </button>
      </div>

      <div className="curve-lfo-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="curve-lfo-node__visualizer-wrap node-box__params">
        <CurveLfoVisualizer nodeId={nodeId} points={points} oneShot={oneShot} stage={stage} />
      </div>

      <div className="curve-lfo-node__params node-box__params">
        <ParamGroup title="Timing" extra={syncParam && <ParamToggle nodeId={nodeId} param={syncParam} label="Sync" />}>
          {timed(RATE_HZ_PARAM_ID, SYNC_DIVISION_PARAM_ID)}
          {knob(byId(PHASE_OFFSET_PARAM_ID))}
          {/* One Shot holds the last point after each trigger. */}
          {knob(oneShotParam)}
          {timed(DELAY_MS_PARAM_ID, DELAY_BEATS_PARAM_ID, 0)}
          {timed(RISE_MS_PARAM_ID, RISE_BEATS_PARAM_ID, 0)}
        </ParamGroup>

        {/* Output stage, see CurveLfoProcessor.h. */}
        <ParamGroup title="Output">
          {knob(byId(UNIPOLAR_PARAM_ID))}
          {knob(byId(AMOUNT_PARAM_ID))}
          {knob(byId(OFFSET_PARAM_ID))}
          {knob(byId(SLEW_MS_PARAM_ID))}
          {/* Quality: Low smooths per block, High per sample. */}
          {knob(byId(QUALITY_PARAM_ID))}
        </ParamGroup>
      </div>
    </div>
  );
}

export const CurveLfoNode = memo(CurveLfoNodeImpl);
