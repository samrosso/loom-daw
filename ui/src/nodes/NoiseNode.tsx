/**
 * Noise node with a scrolling scope.
 * Groups follow the backend chain.
 * The scope paints from "noiseScopes" on the overlay.
 * The backend evaluates the hash; never mirror it.
 * Param and port ids are hand-synced with NoiseModulatorProcessor.h.
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import {
  CollapsibleParamGroup,
  NodeTitle,
  ParamGroup,
  ParamGroupChip,
  ParamGroupToggle,
  ParamKnob,
  ParamSide,
  PortRow,
  SyncLengthRow,
} from "@/nodes/DeviceNode";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { chipButtonClass } from "@/lib/buttonStyles";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { linePaths, screenPx, vizCornerLabel, vizMarker, vizShape, vizVLine, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const RATE_HZ_PARAM_ID = 1;
const SYNC_ENABLED_PARAM_ID = 2;
const SYNC_DIVISION_PARAM_ID = 3;
const SMOOTH_PARAM_ID = 4;
const SEED_PARAM_ID = 5;
const AMOUNT_PARAM_ID = 6;
const OFFSET_PARAM_ID = 7;
const UNIPOLAR_PARAM_ID = 8;
const CHANCE_PARAM_ID = 9;
const STEPS_PARAM_ID = 10;
const BIAS_PARAM_ID = 11;
const LENGTH_PARAM_ID = 12;
const MUTATE_PARAM_ID = 13;
const FREEZE_PARAM_ID = 14;
const SPREAD_PARAM_ID = 15;
const JITTER_PARAM_ID = 16;
const CURVE_PARAM_ID = 17;
const RISE_FALL_PARAM_ID = 18;
const OCTAVES_PARAM_ID = 19;
const ROUGH_PARAM_ID = 20;
const RETRIG_PARAM_ID = 21;
const CORR_B_PARAM_ID = 22;
const GATE_LENGTH_PARAM_ID = 23;
const ROOT_PARAM_ID = 24;
const RANGE_PARAM_ID = 25;
const FREEZE_PASS_PARAM_ID = 27;
// GraphTypes.h kControlSourceQualityParamId.
const QUALITY_PARAM_ID = 500;

// NoiseModulatorProcessor::outBPortId / gateOutPortId.
const OUT_B_PORT_ID = 100;
const GATE_OUT_PORT_ID = 101;

// NoiseModulatorProcessor::scopeCyclesBefore/After.
const SCOPE_CYCLES_BEFORE = 6;
const SCOPE_CYCLES_AFTER = 2;
const SCOPE_CYCLES = SCOPE_CYCLES_BEFORE + SCOPE_CYCLES_AFTER;
// NoiseModulatorProcessor::maxSeed / maxFreezePass.
const MAX_SEED = 9999;
const MAX_FREEZE_PASS = 16777215;

const VIS_MARGIN = 3; // matches LfoNode.tsx
// Gate Out tick lane, screen px.
const GATE_TICK = 2;
const GATE_GAP = 2;
// Fainter than Mod Out, so both read.
const OUT_B_ALPHA = 0.5;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function noiseLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  vizCornerLabel(ctx, box, "+1", "tl");
  vizCornerLabel(ctx, box, "-1", "bl");
}

function NoiseScope({ nodeId, showB, showGates }: { nodeId: number; showB: boolean; showGates: boolean }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const lastPosition = useRef(0);
  const hovered = useRef(false);
  // Read by the live draw after this render.
  const show = useRef({ b: showB, gates: showGates });
  show.current = { b: showB, gates: showGates };

  const { active, invalidate } = useLiveSlot({
    kind: "noise.scope",
    sources: [{ channel: "noiseScopes", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      const scope = liveStore.get("noiseScopes", nodeId);
      if (box.w <= 0 || box.h <= 0 || !scope) return;
      lastPosition.current = scope.position;
      const px = screenPx(ctx);

      ctx.save();
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();

      const windowStart = scope.position - SCOPE_CYCLES_BEFORE;
      const xOf = (position: number) => box.x + ((position - windowStart) / SCOPE_CYCLES) * box.w;
      const lane = show.current.gates ? (GATE_TICK + GATE_GAP) * px : 0;
      const amp = (box.h - lane) / 2 - VIS_MARGIN;
      const mid = box.y + (box.h - lane) / 2;

      // Loop pass starts.
      for (const start of scope.loopStarts) vizVLine(ctx, box, xOf(start));

      const points = (values: number[]) => {
        const xy = new Float32Array(values.length * 2);
        values.forEach((value, j) => {
          xy[2 * j] = xOf((scope.first + j) / scope.samplesPerCycle);
          xy[2 * j + 1] = mid - value * amp;
        });
        return xy;
      };
      vizShape(ctx, "control", linePaths(points(scope.values), mid));
      if (show.current.b && scope.valuesB.length > 0) {
        vizShape(ctx, "control", { line: linePaths(points(scope.valuesB), null).line }, { edgeAlpha: OUT_B_ALPHA });
      }

      if (show.current.gates) {
        ctx.fillStyle = vizColor("midi");
        const y = box.y + box.h - GATE_TICK * px;
        for (let i = 0; i + 1 < scope.gates.length; i += 2) {
          const x0 = xOf(scope.gates[i]);
          const x1 = xOf(scope.gates[i + 1]);
          ctx.fillRect(x0, y, Math.max(px, x1 - x0 - px), GATE_TICK * px);
        }
      }
      ctx.restore();

      // The live position, between past and future.
      vizMarker(ctx, box, box.x + (SCOPE_CYCLES_BEFORE / SCOPE_CYCLES) * box.w, { width: 1.5 });
      if (hovered.current) noiseLabels(ctx, box);
    },
    debug: () => lastPosition.current,
  });

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIZ_HEIGHT.preview}
      className="noise-node__visualizer"
      deps={[active]}
      hoverLabels={!active}
      onHoverChange={(h) => {
        hovered.current = h;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        vizZeroLine(ctx, box, box.y + box.h / 2);
        if (hover && !active) noiseLabels(ctx, box);
      }}
    />
  );
}

// Switching Freeze on stores the pass now playing.
function FreezeChip({
  nodeId,
  freeze,
  passParam,
  loopLength,
}: {
  nodeId: number;
  freeze: ParamDescriptor;
  passParam: ParamDescriptor | undefined;
  loopLength: number;
}) {
  const on = freeze.value >= 0.5;
  const looping = loopLength >= 2;
  const toggle = () => {
    const graph = useGraphStore.getState();
    if (!on && passParam) {
      const position = liveStore.get("noiseScopes", nodeId)?.position ?? 0;
      const pass = Math.min(MAX_FREEZE_PASS, Math.max(0, Math.floor(position / loopLength)));
      graph.setParamValueLive(nodeId, passParam.id, pass);
      void graph.setParamValue(nodeId, passParam.id, pass);
    }
    const v = on ? 0 : 1;
    graph.setParamValueLive(nodeId, freeze.id, v);
    void graph.setParamValue(nodeId, freeze.id, v);
  };
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={freeze.id} className="param-group__toggle-wrap">
      <ParamGroupChip
        on={on && looping}
        label="Freeze"
        title={looping ? "Keep the loop as it plays now" : "Set a Length to freeze the loop"}
        disabled={!looping}
        onClick={toggle}
      />
    </MidiLearnMenu>
  );
}

function NoiseNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  // Drawn only while wired.
  const outBWired = useGraphStore((s) => s.edges.some((e) => e.source === id && e.sourceHandle === String(OUT_B_PORT_ID)));
  const gateWired = useGraphStore((s) => s.edges.some((e) => e.source === id && e.sourceHandle === String(GATE_OUT_PORT_ID)));

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const syncParam = byId(SYNC_ENABLED_PARAM_ID);
  const synced = (syncParam?.value ?? 0) >= 0.5;
  const seedParam = byId(SEED_PARAM_ID);
  const freezeParam = byId(FREEZE_PARAM_ID);
  const loopLength = Math.round(byId(LENGTH_PARAM_ID)?.value ?? 1);
  const looping = loopLength >= 2;
  const frozen = looping && (freezeParam?.value ?? 0) >= 0.5;
  const layered = Math.round(byId(OCTAVES_PARAM_ID)?.value ?? 1) > 1;

  const knob = (param: ParamDescriptor | undefined, disabled?: boolean) =>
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
        kind="noiseModulator"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
        disabled={disabled}
      />
    );

  // Never the current seed. Undo-tracked.
  const reroll = () => {
    const current = Math.round(seedParam?.value ?? 0);
    const next = (current + 1 + Math.floor(Math.random() * MAX_SEED)) % (MAX_SEED + 1);
    void useGraphStore.getState().setParamValue(nodeId, SEED_PARAM_ID, next);
  };

  const rateParam = synced ? byId(SYNC_DIVISION_PARAM_ID) : byId(RATE_HZ_PARAM_ID);

  return (
    <div className={`noise-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="noise-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Noise" />
        {seedParam && (
          <button
            type="button"
            onClick={reroll}
            className={chipButtonClass("neutral")}
            title="Pick a new random Seed"
          >
            Reroll
          </button>
        )}
      </div>

      <div className="noise-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="noise-node__visualizer-wrap node-box__params">
        <NoiseScope nodeId={nodeId} showB={outBWired} showGates={gateWired} />
      </div>

      <div className="noise-node__params node-box__params">
        {/* Clock: Rate slot, Jitter and Retrig. */}
        <ParamGroup title="Clock" extra={syncParam && <ParamGroupToggle nodeId={nodeId} param={syncParam} label="Sync" />}>
          {synced
            ? rateParam && <SyncLengthRow nodeId={nodeId} param={rateParam} canExposeToGroup={canExposeToGroup} />
            : knob(rateParam)}
          {knob(byId(JITTER_PARAM_ID))}
          {knob(byId(RETRIG_PARAM_ID))}
        </ParamGroup>

        {/* Random: Chance, Spread and Bias. */}
        <ParamGroup title="Random">
          {knob(byId(CHANCE_PARAM_ID))}
          {knob(byId(SPREAD_PARAM_ID))}
          {knob(byId(BIAS_PARAM_ID))}
          {knob(seedParam)}
        </ParamGroup>

        {/* Shape: Smooth, Curve, Rise/Fall and Steps. */}
        <ParamGroup title="Shape">
          {knob(byId(SMOOTH_PARAM_ID))}
          {knob(byId(CURVE_PARAM_ID))}
          {knob(byId(RISE_FALL_PARAM_ID))}
          {knob(byId(STEPS_PARAM_ID))}
        </ParamGroup>

        <ParamSide>
          {/* Loop: Length, Mutate, Freeze. */}
          <ParamGroup
            title="Loop"
            extra={
              freezeParam && (
                <FreezeChip nodeId={nodeId} freeze={freezeParam} passParam={byId(FREEZE_PASS_PARAM_ID)} loopLength={loopLength} />
              )
            }
          >
            {knob(byId(LENGTH_PARAM_ID))}
            {knob(byId(MUTATE_PARAM_ID), !looping || frozen)}
          </ParamGroup>
          {/* Layers: faster copies summed, weighted by Rough. */}
          <ParamGroup title="Layers">
            {knob(byId(OCTAVES_PARAM_ID))}
            {knob(byId(ROUGH_PARAM_ID), !layered)}
          </ParamGroup>
        </ParamSide>

        {/* Output: Unipolar, Amount, Offset, Quality. */}
        <ParamGroup title="Output">
          {knob(byId(UNIPOLAR_PARAM_ID))}
          {knob(byId(AMOUNT_PARAM_ID))}
          {knob(byId(OFFSET_PARAM_ID))}
          {knob(byId(QUALITY_PARAM_ID))}
        </ParamGroup>

        {/* Out B follows Mod Out; Gate Out plays notes. */}
        <CollapsibleParamGroup nodeId={nodeId} title="Out B · Gate">
          {knob(byId(CORR_B_PARAM_ID))}
          {knob(byId(GATE_LENGTH_PARAM_ID))}
          {knob(byId(ROOT_PARAM_ID))}
          {knob(byId(RANGE_PARAM_ID))}
        </CollapsibleParamGroup>
      </div>
    </div>
  );
}

export const NoiseNode = memo(NoiseNodeImpl);
