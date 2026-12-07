/**
 * Compressor node with a live gain reduction meter.
 * Reduction arrives at ~30Hz on compressorGainReduction.
 * Param ids are hand-synced with CompressorProcessor.h.
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, tokenColor } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { DETECT_OPTIONS, ParamChips } from "@/nodes/ParamChips";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

const THRESHOLD_PARAM_ID = 1;
const RATIO_PARAM_ID = 2;
const ATTACK_PARAM_ID = 3;
const RELEASE_PARAM_ID = 4;
const MAKEUP_GAIN_PARAM_ID = 5;
const DETECTION_MODE_PARAM_ID = 6;

// Own gauge: reduction scale, not a level meter.
const GR_RANGE_DB = 24;   // 0 down to -24dB drawn.
const GR_HEIGHT_PX = 64;
const GR_WIDTH_PX = 10;

function grToPct(gainReductionDb: number, rangeDb: number): number {
  return Math.min(1, Math.max(0, gainReductionDb / rangeDb));
}

// Fill and digits paint on the live overlay.
// Shared with LimiterNode.tsx and GateNode.tsx, same channel.
// A gate's reduction needs a wider `rangeDb`.
export function GainReductionMeter({
  nodeId,
  rangeDb = GR_RANGE_DB,
  slotKind = "compressor.gr",
}: {
  nodeId: number;
  rangeDb?: number;
  slotKind?: string;
}) {
  const trackRef = useRef<HTMLDivElement>(null);
  const valueRef = useRef<HTMLSpanElement>(null);
  const lastDb = useRef(0);

  useLiveSlot({
    kind: slotKind,
    sources: [{ channel: "compressorGainReduction", key: nodeId }],
    parts: () => [trackRef.current, valueRef.current],
    draw(ctx, [track, value]) {
      const gainReductionDb = liveStore.get("compressorGainReduction", nodeId) ?? 0;
      lastDb.current = gainReductionDb;
      if (track.w > 0) {
        // Fills DOWN from the top.
        ctx.fillStyle = tokenColor("amber-400");
        ctx.fillRect(track.x, track.y, track.w, track.h * grToPct(gainReductionDb, rangeDb));
      }
      const digits = gainReductionDb.toFixed(1);
      drawTextIn(ctx, value, digits === "0.0" ? "0.0 dB" : `-${digits} dB`);
    },
    debug: () => lastDb.current,
  });

  return (
    <div className="compressor-node__gr-row">
      <div
        ref={trackRef}
        className="compressor-node__gr-track"
        style={{ height: GR_HEIGHT_PX, width: GR_WIDTH_PX }}
        // Tooltip updates on hover only, not per tick.
        onPointerEnter={(e) => {
          e.currentTarget.title = `${(liveStore.get("compressorGainReduction", nodeId) ?? 0).toFixed(1)} dB gain reduction`;
        }}
      />
      {/* The fill grows down from 0dB. */}
      <div className="compressor-node__gr-readout">
        <span ref={valueRef} className="compressor-node__gr-value" />
        <span className="compressor-node__gr-label">GR</span>
      </div>
    </div>
  );
}

function CompressorNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const thresholdParam = byId(THRESHOLD_PARAM_ID);
  const ratioParam = byId(RATIO_PARAM_ID);
  const attackParam = byId(ATTACK_PARAM_ID);
  const releaseParam = byId(RELEASE_PARAM_ID);
  const makeupGainParam = byId(MAKEUP_GAIN_PARAM_ID);
  const detectionModeParam = byId(DETECTION_MODE_PARAM_ID);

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
    kind: "compressor",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  return (
    <div className={`compressor-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="compressor-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Compressor" />
      </div>

      <div className="compressor-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="compressor-node__gr-meter">
        <GainReductionMeter nodeId={nodeId} />
      </div>

      <div className="compressor-node__params node-box__params">
        {thresholdParam && <ParamKnob {...paramKnobProps(thresholdParam)} />}
        {ratioParam && <ParamKnob {...paramKnobProps(ratioParam)} />}
        {attackParam && <ParamKnob {...paramKnobProps(attackParam)} />}
        {releaseParam && <ParamKnob {...paramKnobProps(releaseParam)} />}
        {makeupGainParam && <ParamKnob {...paramKnobProps(makeupGainParam)} />}
        {detectionModeParam && (
          <ParamChips nodeId={nodeId} param={detectionModeParam} options={DETECT_OPTIONS} look="segment-fill" cell={1} />
        )}
      </div>
    </div>
  );
}

export const CompressorNode = memo(CompressorNodeImpl);
