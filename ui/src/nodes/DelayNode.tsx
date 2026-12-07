/**
 * Delay node: conditional rows and an echo visualizer.
 * Time resolution mirrors resolveDelayMs() in the backend.
 * The decay pattern is only a decorative sketch.
 * Param ids are hand-synced with DelayProcessor.h.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamGroup, ParamKnob, PortRow, GroupExposeButton, pairGroups } from "@/nodes/DeviceNode";
import { ParamToggle } from "@/nodes/ParamChips";
import { NoteLengthMenu } from "@/lib/length/NoteLengthMenu";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, screenPx, vizCornerLabel, vizLabel, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const SYNC_PARAM_ID = 1;
const LINK_PARAM_ID = 2;
const L_TIME_PARAM_ID = 3;
const L_DIVISION_PARAM_ID = 4;
const L_MOD_PARAM_ID = 5;
const L_OFFSET_PARAM_ID = 6;
const R_TIME_PARAM_ID = 7;
const R_DIVISION_PARAM_ID = 8;
const R_MOD_PARAM_ID = 9;
const R_OFFSET_PARAM_ID = 10;
const FEEDBACK_PARAM_ID = 11;
const PING_PONG_PARAM_ID = 12;
const FILTER_ON_PARAM_ID = 13;
const FILTER_FREQ_PARAM_ID = 14;
const FILTER_WIDTH_PARAM_ID = 15;
const FREEZE_PARAM_ID = 16;
const DRY_WET_PARAM_ID = 17;

// Matches beatsPerDivision in DelayProcessor.cpp.
const BEATS_PER_DIVISION = [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64];
const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];   // Straight, Dotted, Triplet
const MAX_DELAY_MS = 5000;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Mirrors DelayProcessor::resolveDelayMs exactly.
function resolveDelayMs(synced: boolean, freeMs: number, division: number, noteMod: number, offsetMs: number, bpm: number): number {
  const baseMs = synced
    ? BEATS_PER_DIVISION[Math.round(division)] * NOTE_MOD_MULTIPLIER[Math.round(noteMod)] * (60000 / Math.max(1, bpm))
    : freeMs;
  return Math.min(MAX_DELAY_MS, Math.max(1, baseMs + offsetMs));
}

const ECHO_COUNT = 5;

// Echo taps: Left above, Right below, fading.
function DelayVisualizer({
  leftMs,
  rightMs,
  feedbackPct,
  pingPong,
}: {
  leftMs: number;
  rightMs: number;
  feedbackPct: number;
  pingPong: boolean;
}) {
  const fb = Math.min(0.95, Math.max(0, feedbackPct / 100));
  const maxMs = Math.max(leftMs, rightMs) * (ECHO_COUNT + 0.6);
  // t is a fraction of the visible span.
  const ticks: { t: number; side: "top" | "bottom"; level: number }[] = [];
  for (let n = 1; n <= ECHO_COUNT; n++) {
    const level = Math.max(0.08, Math.pow(fb, n - 1));
    if (pingPong) {
      // Simplified ping-pong: spaced by Left time only.
      const t = n * leftMs;
      if (t > maxMs) break;
      ticks.push({ t: t / maxMs, side: n % 2 === 1 ? "top" : "bottom", level });
    } else {
      const tL = n * leftMs;
      const tR = n * rightMs;
      if (tL <= maxMs) ticks.push({ t: tL / maxMs, side: "top", level });
      if (tR <= maxMs) ticks.push({ t: tR / maxMs, side: "bottom", level });
    }
  }

  return (
    <VizCanvas
      height={VIZ_HEIGHT.standard}
      className="delay-node__visualizer"
      deps={[ticks.map((k) => `${k.t},${k.side},${k.level}`).join(";"), maxMs]}
      draw={({ ctx, box, hover }) => {
        const mid = box.y + box.h / 2;
        const reach = box.h / 2 - 3;
        const px = devicePx(ctx);
        // Whole device pixels keep faint echoes sharp.
        const barW = Math.max(1, Math.round((2 * screenPx(ctx)) / px)) * px;
        vizZeroLine(ctx, box, mid);
        const bar = (xRaw: number, side: "top" | "bottom", level: number) => {
          const x = Math.round(xRaw / px) * px;
          const h = reach * (0.2 + 0.8 * level);
          ctx.fillStyle = vizColor("audio", 0.25 + 0.75 * level);
          ctx.fillRect(x, side === "top" ? mid - h : mid, barW, h);
        };
        // The dry impulse, on the Left side.
        bar(box.x + 1, "top", 1);
        for (const k of ticks) bar(box.x + k.t * box.w - barW / 2, k.side, k.level);
        if (!hover) return;
        // Labels go right, clear of the dry impulse.
        vizCornerLabel(ctx, box, "L", "tr");
        vizCornerLabel(ctx, box, "R", "br");
        vizLabel(ctx, `${Math.round(maxMs)} ms`, box.x + box.w - 3, mid - 1, "right", "bottom");
      }}
    />
  );
}

function DelayNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const tempo = useGraphStore((s) => s.tempo);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setParamValue = useGraphStore((s) => s.setParamValue);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const syncParam = byId(SYNC_PARAM_ID);
  const linkParam = byId(LINK_PARAM_ID);
  const lTimeParam = byId(L_TIME_PARAM_ID);
  const lDivisionParam = byId(L_DIVISION_PARAM_ID);
  const lModParam = byId(L_MOD_PARAM_ID);
  const lOffsetParam = byId(L_OFFSET_PARAM_ID);
  const rTimeParam = byId(R_TIME_PARAM_ID);
  const rDivisionParam = byId(R_DIVISION_PARAM_ID);
  const rModParam = byId(R_MOD_PARAM_ID);
  const rOffsetParam = byId(R_OFFSET_PARAM_ID);
  const feedbackParam = byId(FEEDBACK_PARAM_ID);
  const pingPongParam = byId(PING_PONG_PARAM_ID);
  const filterOnParam = byId(FILTER_ON_PARAM_ID);
  const filterFreqParam = byId(FILTER_FREQ_PARAM_ID);
  const filterWidthParam = byId(FILTER_WIDTH_PARAM_ID);
  const freezeParam = byId(FREEZE_PARAM_ID);
  const dryWetParam = byId(DRY_WET_PARAM_ID);

  const synced = (syncParam?.value ?? 1) >= 0.5;
  const linked = (linkParam?.value ?? 1) >= 0.5;
  const pingPongOn = (pingPongParam?.value ?? 0) >= 0.5;
  const filterOn = (filterOnParam?.value ?? 0) >= 0.5;

  const leftMs = resolveDelayMs(
    synced,
    lTimeParam?.value ?? 375,
    lDivisionParam?.value ?? 3,
    lModParam?.value ?? 0,
    lOffsetParam?.value ?? 0,
    tempo
  );
  const rightMs = linked
    ? leftMs
    : resolveDelayMs(synced, rTimeParam?.value ?? 375, rDivisionParam?.value ?? 3, rModParam?.value ?? 0, rOffsetParam?.value ?? 0, tempo);

  // Division+Mod spans two params, so no ParamKnob.
  const commitParam = async (targetParamId: number, v: number) => {
    setParamValueLive(nodeId, targetParamId, v);
    await setParamValue(nodeId, targetParamId, v);
  };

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
    kind: "delay",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  // Synced shows a Division+Mod picker instead.
  const channelTime = (
    timeParam: ParamDescriptor | undefined,
    divisionParam: ParamDescriptor | undefined,
    modParam: ParamDescriptor | undefined,
  ) => {
    if (!synced) return timeParam && <ParamKnob {...paramKnobProps(timeParam)} />;
    if (!divisionParam || !modParam) return null;
    return (
      <ParamCell
        name="Time"
        corner={
          data.parentGroupId !== 0 ? (
            <GroupExposeButton
              nodeId={nodeId}
              paramId={divisionParam.id}
              exposedToGroup={!!divisionParam.exposedToGroup}
              className={`device-node__param-corner device-node__param-corner--left${divisionParam.exposedToGroup ? " device-node__param-corner--on" : ""}`}
            />
          ) : undefined
        }
      >
        <NoteLengthMenu
          divisionIndex={Math.round(divisionParam.value)}
          onDivisionChange={(v) => void commitParam(divisionParam.id, v)}
          modIndex={Math.round(modParam.value)}
          onModChange={(v) => void commitParam(modParam.id, v)}
        />
      </ParamCell>
    );
  };

  return (
    <div className={`delay-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="delay-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Delay" />
      </div>

      <div className="delay-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="delay-node__visualizer-wrap node-box__params">
        <DelayVisualizer leftMs={leftMs} rightMs={rightMs} feedbackPct={feedbackParam?.value ?? 0} pingPong={pingPongOn} />
      </div>

      {/* Options row, then groups in side-by-side pairs. */}
      <div className="delay-node__params node-box__params">
        {syncParam && <ParamKnob {...paramKnobProps(syncParam)} />}
        {linkParam && <ParamKnob {...paramKnobProps(linkParam)} />}
        {freezeParam && <ParamKnob {...paramKnobProps(freezeParam)} />}
        {dryWetParam && <ParamKnob {...paramKnobProps(dryWetParam)} />}

        {pairGroups(
          [
            <ParamGroup key="left" title={linked ? "L + R" : "Left"}>
              {channelTime(lTimeParam, lDivisionParam, lModParam)}
              {lOffsetParam && <ParamKnob {...paramKnobProps(lOffsetParam)} />}
            </ParamGroup>,
            !linked && (
              <ParamGroup key="right" title="Right">
                {channelTime(rTimeParam, rDivisionParam, rModParam)}
                {rOffsetParam && <ParamKnob {...paramKnobProps(rOffsetParam)} />}
              </ParamGroup>
            ),
            <ParamGroup key="feedback" title="Feedback">
              {feedbackParam && <ParamKnob {...paramKnobProps(feedbackParam)} />}
              {pingPongParam && <ParamKnob {...paramKnobProps(pingPongParam)} />}
            </ParamGroup>,
            // Group title switches Filter; knobs dim while off.
            <ParamGroup
              key="filter"
              title="Filter"
              off={!filterOn}
              extra={filterOnParam && <ParamToggle nodeId={nodeId} param={filterOnParam} label={filterOn ? "On" : "Off"} />}
            >
              {filterFreqParam && <ParamKnob {...paramKnobProps(filterFreqParam)} disabled={!filterOn} />}
              {filterWidthParam && <ParamKnob {...paramKnobProps(filterWidthParam)} disabled={!filterOn} />}
            </ParamGroup>,
          ].filter(Boolean)
        )}
      </div>
    </div>
  );
}

export const DelayNode = memo(DelayNodeImpl);
