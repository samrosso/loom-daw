/**
 * The Compressor node — bespoke component (not DeviceNode's generic path),
 * for the same reason FilterNode.tsx is: a visualizer needs somewhere to
 * draw. Unlike Filter's static-per-settings response curve, gain reduction
 * is genuinely time-varying (it depends on the live input signal, not just
 * the current knob values), so — like LfoNode's phase — it's a live push-
 * event-driven readout: CompressorProcessor::getCurrentGainReductionDb(),
 * polled at ~30Hz via ProjectController::pollAllNodeState()'s Compressor scan and
 * LiveStateBridge::pushCompressorGainReductionEvent, landing in the store's
 * compressorGainReduction slice via bridge.onCompressorGainReductionUpdate.
 *
 * Also renders the node's two audio inputs (Audio In, Sidechain — see
 * CompressorProcessor.h's "sidechain bus" DESIGN NOTE) through the ordinary
 * shared PortRow, same as any other node's ports; the Sidechain port needs
 * no special-case rendering, it's an always-present port like any other,
 * just optionally wired.
 *
 * Param ids below are Source/Nodes/CompressorProcessor.h's own constexpr
 * ids, hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts
 * gotcha).
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, tokenColor } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const THRESHOLD_PARAM_ID = 1;
const RATIO_PARAM_ID = 2;
const ATTACK_PARAM_ID = 3;
const RELEASE_PARAM_ID = 4;
const MAKEUP_GAIN_PARAM_ID = 5;
const DETECTION_MODE_PARAM_ID = 6;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// A gain-reduction meter reads downward from 0dB (no reduction) rather than
// a level meter's upward-from-floor scale (nodes/meterShared.tsx), so it's
// its own small gauge rather than a reuse of AdvancedDbMeter/ChannelDbMeter
// — those are keyed to a -60..0dBFS *level* span, not a 0..-24dB *reduction*
// span, and coloring "more reduction" red would send the wrong signal (a
// compressor working hard isn't a fault the way a hot level is).
const GR_RANGE_DB = 24;   // 0 (no reduction) .. -24dB drawn range
const GR_HEIGHT_PX = 64;
const GR_WIDTH_PX = 10;

function grToPct(gainReductionDb: number, rangeDb: number): number {
  return Math.min(1, Math.max(0, gainReductionDb / rangeDb));
}

// A Compressor's gain reduction changes on most ~30Hz ticks, so the fill and
// the readout digits are painted on the live overlay: the DOM keeps the track
// box and the readout's box and never changes during playback.
// Shared with LimiterNode.tsx and GateNode.tsx: all three publish on the same
// compressorGainReduction channel, keyed by node id. `rangeDb` is the drawn
// span (a gate's reduction runs far past a compressor's).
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
      drawTextIn(ctx, value, `-${gainReductionDb.toFixed(1)} dB`);
    },
    debug: () => lastDb.current,
  });

  return (
    <div className="compressor-node__gr-row">
      <div
        ref={trackRef}
        className="compressor-node__gr-track"
        style={{ height: GR_HEIGHT_PX, width: GR_WIDTH_PX }}
        // The live figure goes into the tooltip once, when the pointer arrives,
        // rather than on every tick.
        onPointerEnter={(e) => {
          e.currentTarget.title = `${(liveStore.get("compressorGainReduction", nodeId) ?? 0).toFixed(1)} dB gain reduction`;
        }}
      />
      {/* The fill (see GainReductionMeter's comment) grows DOWN from the top:
          0dB (no reduction) sits at the top of the gauge, matching how a GR
          meter reads on real hardware/plugins (idle = empty, working =
          filling downward). */}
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
        {detectionModeParam && <ParamKnob {...paramKnobProps(detectionModeParam)} />}
      </div>
    </div>
  );
}

export const CompressorNode = memo(CompressorNodeImpl);
