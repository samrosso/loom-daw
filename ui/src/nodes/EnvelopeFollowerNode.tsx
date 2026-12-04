/**
 * The Envelope Follower node: modulation system, bespoke component for a
 * scrolling level history. Audio In, Mod Out, see
 * Source/Nodes/EnvelopeFollowerProcessor.h.
 *
 * The history is drawn on the live overlay from the "envelopeFollowerStates"
 * channel: the backend writes one display hop every 5 ms (that header's
 * "display history" DESIGN NOTE) and each tick carries only the hops new
 * since the previous one, so the history lives in this component's closure,
 * never in the store (PitchTrackerNode.tsx's trail, same scheme). The input
 * level is the audio, the follower output the control signal, both on one
 * dB axis whose bottom sits a little under Floor: Floor is where Mod Out is
 * 0, the top line is 0 dBFS where it is 1. Gain lifts the output above the
 * input; Attack and Release show as the output's rise and fall.
 *
 * The params sit in two titled groups following the backend's chain:
 * Detector (RMS as its title chip, Attack, Release) then Output (Gain,
 * Floor, Quality).
 *
 * Param ids are EnvelopeFollowerProcessor.h's constexpr ids, hand-synced (no
 * shared schema, see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamGroupToggle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { linePaths, vizHLine, vizLabel, vizShape, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { formatDb } from "@/lib/format";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const RMS_PARAM_ID = 1;
const GAIN_PARAM_ID = 2;
const ATTACK_PARAM_ID = 3;
const RELEASE_PARAM_ID = 4;
const FLOOR_PARAM_ID = 5;
// Source/Graph/GraphTypes.h kControlSourceQualityParamId.
const QUALITY_PARAM_ID = 500;

// EnvelopeFollowerProcessor::defaultFloorDb.
const DEFAULT_FLOOR_DB = -60;

const HISTORY_SECONDS = 3;
// Hops kept: HISTORY_SECONDS at the processor's 200 hops/s, with headroom.
const HISTORY = 1024;

// Keeps the 0 dBFS line, and a trace at it, off the top border.
const TOP_MARGIN = 3;
// FilterNode.tsx's input spectrum fill.
const INPUT_FILL_ALPHA = 0.2;

// DESIGN NOTE: the axis runs from a little under Floor to 0 dBFS rather than
// over a fixed dB range. Mod Out is linear in dB between those two, so the
// output trace's height IS the modulation value, and turning Floor visibly
// rescales the input the way it rescales the output. The margin under Floor
// shows the input dropping out of the range, where the output sits at 0.
function axisBottomDb(floorDb: number): number {
  return floorDb - Math.max(6, -floorDb * 0.2);
}

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

interface History {
  input: Float32Array; // dB
  output: Float32Array; // 0..1
  write: number;
  count: number;
  lastSeq: number;
}

function dbAxis(box: VizBox, floorDb: number) {
  const bottomDb = axisBottomDb(floorDb);
  const top = box.y + TOP_MARGIN;
  const span = box.y + box.h - top;
  const yOf = (db: number) => {
    const t = Math.max(0, Math.min(1, db / bottomDb));
    return Math.max(box.y, top + t * span);
  };
  return { yOf, floorY: yOf(floorDb), topY: yOf(0) };
}

function referenceLines(ctx: CanvasRenderingContext2D, box: VizBox, floorDb: number): void {
  const { floorY, topY } = dbAxis(box, floorDb);
  vizHLine(ctx, box, topY);
  // Floor is the output's zero.
  vizZeroLine(ctx, box, floorY);
}

function axisLabels(ctx: CanvasRenderingContext2D, box: VizBox, floorDb: number): void {
  const { floorY, topY } = dbAxis(box, floorDb);
  vizLabel(ctx, formatDb(0), box.x + 3, topY + 2, "left", "top");
  vizLabel(ctx, formatDb(floorDb), box.x + 3, floorY - 2, "left", "bottom");
}

function FollowerHistory({ nodeId, floorDb }: { nodeId: number; floorDb: number }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hovered = useRef(false);
  // Read by the live draw, which outlives this render.
  const floor = useRef(floorDb);
  floor.current = floorDb;
  const history = useRef<History>({
    input: new Float32Array(HISTORY),
    output: new Float32Array(HISTORY),
    write: 0,
    count: 0,
    lastSeq: -1,
  });

  const { active, invalidate } = useLiveSlot({
    kind: "envelopeFollower.history",
    sources: [{ channel: "envelopeFollowerStates", key: nodeId }],
    parts: () => [canvasRef.current],
    onData() {
      const s = liveStore.get("envelopeFollowerStates", nodeId);
      const h = history.current;
      if (s === undefined || s.seq === h.lastSeq) return;
      h.lastSeq = s.seq;
      const n = Math.min(s.input.length, s.output.length);
      for (let i = 0; i < n; i++) {
        h.input[h.write] = s.input[i];
        h.output[h.write] = s.output[i];
        h.write = (h.write + 1) % HISTORY;
        h.count = Math.min(HISTORY, h.count + 1);
      }
    },
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      const floorDb = floor.current;
      const { yOf, floorY } = dbAxis(box, floorDb);
      const h = history.current;
      const fps = liveStore.get("envelopeFollowerStates", nodeId)?.fps || 200;
      const span = Math.min(HISTORY, Math.round(fps * HISTORY_SECONDS));

      // One point per layout px column, each the loudest hop under it, so a
      // transient keeps its peak however many hops share the column.
      const cols = Math.max(1, Math.round(box.w));
      const perCol = span / cols;
      const colW = box.w / cols;
      const inXy: number[] = [];
      const outXy: number[] = [];
      for (let c = 0; c < cols; c++) {
        // Ages run back from the newest hop, which sits at the right edge.
        const newest = Math.floor((cols - 1 - c) * perCol);
        const oldest = Math.max(newest + 1, Math.floor((cols - c) * perCol));
        if (newest >= h.count) continue;
        let inDb = -Infinity;
        let out = 0;
        for (let age = newest; age < oldest && age < h.count; age++) {
          const i = (h.write - 1 - age + HISTORY * 2) % HISTORY;
          if (h.input[i] > inDb) inDb = h.input[i];
          if (h.output[i] > out) out = h.output[i];
        }
        const x = box.x + (c + 0.5) * colW;
        inXy.push(x, yOf(inDb));
        // Mod Out 0..1 is Floor..0 dB on this axis.
        outXy.push(x, yOf(floorDb - out * floorDb));
      }

      if (inXy.length > 0) {
        // The input is the backdrop the output reads against, the Filter
        // node's input spectrum alpha.
        vizShape(ctx, "audio", linePaths(inXy, box.y + box.h), { fillAlpha: INPUT_FILL_ALPHA });
        vizShape(ctx, "control", linePaths(outXy, floorY));
      }
      if (hovered.current) axisLabels(ctx, box, floorDb);
    },
    debug: () => history.current.lastSeq,
  });

  // Floor sets the axis: redraw the history on it even with the audio stopped.
  useEffect(() => invalidate(), [invalidate, floorDb]);

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIZ_HEIGHT.standard}
      className="envelope-follower-node__visualizer"
      deps={[active, floorDb]}
      hoverLabels={!active}
      onHoverChange={(over) => {
        hovered.current = over;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        referenceLines(ctx, box, floorDb);
        if (hover && !active) axisLabels(ctx, box, floorDb);
      }}
    />
  );
}

function EnvelopeFollowerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const rmsParam = byId(RMS_PARAM_ID);
  const floorDb = byId(FLOOR_PARAM_ID)?.value ?? DEFAULT_FLOOR_DB;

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
        kind="envelopeFollower"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`envelope-follower-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="envelope-follower-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Envelope Follower" />
      </div>

      <div className="envelope-follower-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="envelope-follower-node__visualizer-wrap node-box__params">
        <FollowerHistory nodeId={nodeId} floorDb={floorDb} />
      </div>

      <div className="envelope-follower-node__params node-box__params">
        {/* Detector: Peak or RMS (the chip), then one-pole ballistics,
            Attack while the input rises above the envelope, Release while
            it falls below. */}
        <ParamGroup title="Detector" extra={rmsParam && <ParamGroupToggle nodeId={nodeId} param={rmsParam} label="RMS" />}>
          {knob(byId(ATTACK_PARAM_ID))}
          {knob(byId(RELEASE_PARAM_ID))}
        </ParamGroup>

        {/* Output stage: Gain shifts the level in dB, then Floor..0 dBFS
            maps to 0..1. Quality: Low (per-block delivery) vs High
            (per-sample), see GraphTypes.h's kControlSourceQualityParamId. */}
        <ParamGroup title="Output">
          {knob(byId(GAIN_PARAM_ID))}
          {knob(byId(FLOOR_PARAM_ID))}
          {knob(byId(QUALITY_PARAM_ID))}
        </ParamGroup>
      </div>
    </div>
  );
}

export const EnvelopeFollowerNode = memo(EnvelopeFollowerNodeImpl);
