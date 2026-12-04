/**
 * The Custom Curve node â€” modulation system, bespoke component (not
 * DeviceNode's generic path) for the same reasons Source/Nodes/
 * LfoProcessor.h's own comment gives for LfoNode.tsx, plus one more: a
 * curve visualizer needs somewhere to draw, Rate needs to swap shape (a
 * continuous Hz knob vs. a fixed-division select) depending on Sync, AND
 * the waveform itself needs a real drag-to-edit surface, too big to fit in
 * this compact node â€” see CurveLfoEditor.tsx, opened by the "Edit"
 * button below in the docked bottom panel (EditorPanel.tsx), the same
 * "compact node + a bigger panel for real editing" split
 * PianoRollNode.tsx/PianoRollEditor.tsx already established. Still
 * reuses ParamKnob/PortRow directly for every actual control, same as
 * LfoNode.tsx/EnvelopeNode.tsx do.
 *
 * Param ids below are Source/Nodes/CurveLfoProcessor.h's own constexpr ids,
 * hand-synced (no shared schema â€” see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useMemo, useRef } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { VizCurvePreview } from "@/lib/viz/VizCurvePreview";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { NodeTitle, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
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
import type { ParamDescriptor, PortDescriptor } from "@/types";
// Source/Graph/GraphTypes.h kControlSourceQualityParamId â€” the Low/High
// per-sample-delivery select shared by every Control-rate modulation source.
const QUALITY_PARAM_ID = 500;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.preview;
const VIS_MARGIN = 3; // matches LfoNode.tsx's own VIS_MARGIN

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
  // The playhead is painted on the live overlay; the canvas below is static.
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useVisualizerPlayhead(canvasRef, "curveLfoPhases", nodeId);
  // Like LfoNode, the preview shows the output, Amount/Offset/Unipolar
  // applied. Only then is it sampled: the plain path is exact and cheaper.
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

  // Rate, Delay and Rise each have one Hz/ms param and one beats param.
  // Sync picks which one shows, never both, same swap LfoNode.tsx's own
  // Rate does.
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
          className={chipButtonClass("neutral", "curve-lfo-node__edit-button")}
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
        {knob(syncParam)}
        {timed(RATE_HZ_PARAM_ID, SYNC_DIVISION_PARAM_ID)}
        {knob(byId(PHASE_OFFSET_PARAM_ID))}
        {/* One Shot runs the curve once per trigger and holds its last
            point. Delay/Rise fade the output in after each trigger. */}
        {knob(oneShotParam)}
        {timed(DELAY_MS_PARAM_ID, DELAY_BEATS_PARAM_ID, 0)}
        {timed(RISE_MS_PARAM_ID, RISE_BEATS_PARAM_ID, 0)}

        {/* The output stage, CurveLfoProcessor.h's "output stage" DESIGN
            NOTE: Unipolar maps the drawn -1..1 onto 0..1, Amount/Offset
            scale and shift like the LFO's, Slew rounds off hard edges. */}
        {knob(byId(UNIPOLAR_PARAM_ID))}
        {knob(byId(AMOUNT_PARAM_ID))}
        {knob(byId(OFFSET_PARAM_ID))}
        {knob(byId(SLEW_MS_PARAM_ID))}

        {/* Quality: Low (per-block delivery, ~10ms target smoothing) vs High
            (per-sample delivery straight into the target, no smoothing) â€”
            see Source/Graph/GraphTypes.h's kControlSourceQualityParamId.
            Renders as a checkbox (stepped, range 0..1). */}
        {knob(byId(QUALITY_PARAM_ID))}
      </div>
    </div>
  );
}

export const CurveLfoNode = memo(CurveLfoNodeImpl);
