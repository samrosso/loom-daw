/**
 * The Stereo Utility node: mid/side Width, Trim Gain and per-channel Invert,
 * see Source/Nodes/StereoUtilityProcessor.h. Bespoke for a live view of what
 * the node outputs: a goniometer on the left, Correlation and Width bars on
 * the right.
 *
 * Fed by the "stereoUtilityStates" channel (LiveStateBridge::
 * pushStereoUtilityEvent): the processor runs the Meter node's
 * StereoAnalyzer on its output. The goniometer trail and the correlation
 * hold reuse the Meter's own code (meter/gonioDraw.ts, meter/stereoDraw.ts,
 * meterSession's createCorrelationHold); the trail lives in this component's closure, never
 * in the store.
 *
 * Param ids are StereoUtilityProcessor.h's constexpr ids, hand-synced (no
 * shared schema, see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, ParamToggleDuo, PortRow } from "@/nodes/DeviceNode";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizVLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizPalette } from "@/lib/viz/vizStyle";
import { useLazyRef } from "@/nodes/meterShared";
import { drawGonioGrid, drawGonioTrail, gonioLabels, pushGonioFrame, type GonioFrame } from "@/nodes/meter/gonioDraw";
import { createCorrelationHold } from "@/nodes/meter/meterSession";
import { barFill, barLabels, barTicks, corrX, regions, sideOverMid, widthX } from "@/nodes/meter/stereoDraw";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const WIDTH_PARAM_ID = 1;
const INVERT_L_PARAM_ID = 2;
const INVERT_R_PARAM_ID = 3;
const TRIM_GAIN_PARAM_ID = 4;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function StereoView({ nodeId }: { nodeId: number }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hovered = useRef(false);
  const s = useLazyRef(() => ({
    history: [] as GonioFrame[],
    lastX: null as number[] | null,
    hold: createCorrelationHold(),
    correlation: 0,
  }));

  const { active, invalidate } = useLiveSlot({
    kind: "stereoUtility.view",
    sources: [{ channel: "stereoUtilityStates", key: nodeId }],
    parts: () => [canvasRef.current],
    // Every tick's frame goes into the trail even when frames drop.
    onData() {
      const st = liveStore.get("stereoUtilityStates", nodeId);
      if (st === undefined || st.gonioX === s.lastX) return;
      s.lastX = st.gonioX;
      pushGonioFrame(s.history, { x: st.gonioX, y: st.gonioY });
    },
    draw(ctx, [part]) {
      const box = insideBorder(part);
      const st = liveStore.get("stereoUtilityStates", nodeId);
      if (box.w <= 0 || box.h <= 0 || st === undefined) return;
      const r = regions(box);

      // A loud or wide signal reaches past the plot; keep it off the bars.
      ctx.save();
      ctx.beginPath();
      ctx.rect(r.gonio.x, r.gonio.y, r.gonio.w, r.gonio.h);
      ctx.clip();
      drawGonioTrail(ctx, r.gonio, s.history);
      ctx.restore();

      s.correlation = st.correlation;
      const held = s.hold(st.correlation);
      const ratio = sideOverMid(st.width);
      barFill(ctx, r.corr, corrX(r.corr, 0), corrX(r.corr, st.correlation));
      barFill(ctx, r.width, r.width.x, widthX(r.width, ratio));
      barTicks(ctx, r);
      // The lowest recent correlation, the Meter's hold. A neutral marker.
      const hx = corrX(r.corr, held);
      ctx.fillStyle = vizPalette().marker;
      ctx.fillRect(Math.max(r.corr.x, Math.min(hx - 1, r.corr.x + r.corr.w - 2)), r.corr.y - 1, 2, r.corr.h + 2);

      if (hovered.current) {
        gonioLabels(ctx, r.gonio);
        barLabels(ctx, r, { correlation: st.correlation, ratio });
      }
    },
    debug: () => s.correlation,
  });

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIZ_HEIGHT.standard}
      className="stereo-utility-node__visualizer"
      deps={[active]}
      hoverLabels={!active}
      onHoverChange={(over) => {
        hovered.current = over;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        const r = regions(box);
        drawGonioGrid(ctx, r.gonio);
        vizVLine(ctx, box, r.gonio.x + r.gonio.w);
        ctx.fillStyle = vizPalette().grid;
        ctx.fillRect(r.corr.x, r.corr.y, r.corr.w, r.corr.h);
        ctx.fillRect(r.width.x, r.width.y, r.width.w, r.width.h);
        barTicks(ctx, r);
        if (hover && !active) {
          gonioLabels(ctx, r.gonio);
          barLabels(ctx, r);
        }
      }}
    />
  );
}

function StereoUtilityNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const invertL = byId(INVERT_L_PARAM_ID);
  const invertR = byId(INVERT_R_PARAM_ID);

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
        kind="stereoutility"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`stereo-utility-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="stereo-utility-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Stereo Utility" />
      </div>

      <div className="stereo-utility-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="stereo-utility-node__visualizer-wrap node-box__params">
        <StereoView nodeId={nodeId} />
      </div>

      {/* The processor's order: Width on mid/side, then Invert, then Trim. */}
      <div className="stereo-utility-node__params node-box__params">
        {knob(byId(WIDTH_PARAM_ID))}
        {invertL && invertR && (
          <ParamToggleDuo
            nodeId={nodeId}
            name="Invert"
            params={[
              { param: invertL, label: "L" },
              { param: invertR, label: "R" },
            ]}
          />
        )}
        {knob(byId(TRIM_GAIN_PARAM_ID))}
      </div>
    </div>
  );
}

export const StereoUtilityNode = memo(StereoUtilityNodeImpl);
