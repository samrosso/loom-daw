/**
 * Envelope Follower node with a scrolling level history.
 * Each tick carries only new hops, 5 ms apart.
 * So history lives in this closure, not the store.
 * Floor is Mod Out 0; 0 dBFS is 1.
 * Param ids are hand-synced with EnvelopeFollowerProcessor.h.
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamToggle } from "@/nodes/ParamChips";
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
// GraphTypes.h kControlSourceQualityParamId.
const QUALITY_PARAM_ID = 500;

// EnvelopeFollowerProcessor::defaultFloorDb.
const DEFAULT_FLOOR_DB = -60;

const HISTORY_SECONDS = 3;
// HISTORY_SECONDS at 200 hops/s, with headroom.
const HISTORY = 1024;

// Keeps the 0 dBFS line off the border.
const TOP_MARGIN = 3;
// Matches FilterNode.tsx's input spectrum.
const INPUT_FILL_ALPHA = 0.2;

// DESIGN NOTE: axis runs from under Floor to 0 dBFS.
// So trace height is the modulation value.
// The margin shows input dropping out of range.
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
  // Read by the live draw after this render.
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

      // Each column takes its loudest hop, keeping transients.
      const cols = Math.max(1, Math.round(box.w));
      const perCol = span / cols;
      const colW = box.w / cols;
      const inXy: number[] = [];
      const outXy: number[] = [];
      for (let c = 0; c < cols; c++) {
        // Newest hop sits at the right edge.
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
        // Input is the backdrop for the output.
        vizShape(ctx, "audio", linePaths(inXy, box.y + box.h), { fillAlpha: INPUT_FILL_ALPHA });
        vizShape(ctx, "control", linePaths(outXy, floorY));
      }
      if (hovered.current) axisLabels(ctx, box, floorDb);
    },
    debug: () => history.current.lastSeq,
  });

  // Redraw on Floor change, even with audio stopped.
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
        {/* Detector: Peak or RMS, then Attack and Release. */}
        <ParamGroup title="Detector" extra={rmsParam && <ParamToggle nodeId={nodeId} param={rmsParam} label="RMS" />}>
          {knob(byId(ATTACK_PARAM_ID))}
          {knob(byId(RELEASE_PARAM_ID))}
        </ParamGroup>

        {/* Output: Gain, Floor..0 dBFS to 0..1, Quality. */}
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
