/**
 * MIDI Velocity - MIDI in, MIDI out, every Note On's velocity reshaped. See
 * Source/Nodes/MidiVelocityProcessor.h.
 *
 * Bespoke rather than DeviceNode for the transfer curve: input velocity
 * 1..127 across, output velocity 1..127 up, computed here from the four
 * params with the processor's own arithmetic (mapVelocity below), so Scale
 * tilts it, Offset lifts it and Min/Max flatten its ends as the knobs move.
 * The diagonal is "unchanged". Recent Note Ons show as neutral dots at
 * (in, out) on the curve, fading out (midiNoteActivity.ts).
 *
 * The knobs sit in two groups following the processor's order: Shape
 * (Scale, then Offset) and Range (Min/Max, applied last).
 *
 * Param ids are MidiVelocityProcessor.h's constexpr ids, hand-synced (no
 * shared schema, see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { markerAlpha, useNoteActivitySlot, type NoteMarker } from "@/nodes/midiNoteActivity";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, linePaths, vizDot, vizHLine, vizLabel, vizShape, vizVLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizPalette } from "@/lib/viz/vizStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const SCALE_PARAM_ID = 1;
const OFFSET_PARAM_ID = 2;
const MIN_PARAM_ID = 3;
const MAX_PARAM_ID = 4;

// MidiVelocityProcessor's clamps.
const MAX_SCALE = 2;
const MAX_OFFSET = 127;
const VEL_MIN = 1;
const VEL_MAX = 127;

// Keeps a curve pinned at 127 off the top border.
const TOP_MARGIN = 3;

interface VelocityParams {
  scale: number;
  offset: number;
  min: number;
  max: number;
}

const clamp = (v: number, lo: number, hi: number) => Math.min(hi, Math.max(lo, v));
// std::round / std::lround: half away from zero.
const roundHalfAway = (v: number) => Math.sign(v) * Math.round(Math.abs(v));

/**
 * MidiVelocityProcessor::mapVelocity, mirrored: round(in * Scale) + Offset,
 * clamped to Min..Max (swapped when crossed), then to 1..127. The product
 * is taken in float32 like the C++, so a rounding boundary lands the same.
 */
export function mapVelocity(incoming: number, p: VelocityParams): number {
  const s = clamp(p.scale, 0, MAX_SCALE);
  const o = clamp(roundHalfAway(p.offset), -MAX_OFFSET, MAX_OFFSET);
  const a = clamp(roundHalfAway(p.min), VEL_MIN, VEL_MAX);
  const b = clamp(roundHalfAway(p.max), VEL_MIN, VEL_MAX);
  const scaled = roundHalfAway(Math.fround(Math.fround(incoming) * Math.fround(s))) + o;
  return clamp(clamp(scaled, Math.min(a, b), Math.max(a, b)), VEL_MIN, VEL_MAX);
}

function axes(box: VizBox) {
  const top = box.y + TOP_MARGIN;
  const bottom = box.y + box.h;
  const xOf = (v: number) => box.x + ((v - VEL_MIN) / (VEL_MAX - VEL_MIN)) * box.w;
  const yOf = (v: number) => bottom - ((v - VEL_MIN) / (VEL_MAX - VEL_MIN)) * (bottom - top);
  return { xOf, yOf };
}

function drawStatic(ctx: CanvasRenderingContext2D, box: VizBox, p: VelocityParams): void {
  const { xOf, yOf } = axes(box);
  // Major lines only: the middle of each axis, then the unity diagonal one
  // step brighter, as the zero line is elsewhere.
  vizVLine(ctx, box, xOf(64));
  vizHLine(ctx, box, yOf(64));
  ctx.save();
  ctx.strokeStyle = vizPalette().zero;
  ctx.lineWidth = devicePx(ctx);
  ctx.beginPath();
  ctx.moveTo(xOf(VEL_MIN), yOf(VEL_MIN));
  ctx.lineTo(xOf(VEL_MAX), yOf(VEL_MAX));
  ctx.stroke();
  ctx.restore();

  const xy: number[] = [];
  for (let v = VEL_MIN; v <= VEL_MAX; v++) xy.push(xOf(v), yOf(mapVelocity(v, p)));
  vizShape(ctx, "midi", linePaths(xy, box.y + box.h));
}

function drawLabels(ctx: CanvasRenderingContext2D, box: VizBox, p: VelocityParams): void {
  const { yOf } = axes(box);
  vizLabel(ctx, "Out 127", box.x + 3, box.y + 2, "left", "top");
  vizLabel(ctx, "In 127", box.x + box.w - 3, box.y + box.h - 2, "right", "bottom");
  // The two ends of the curve, where Min/Max and Offset show most, kept
  // clear of the axis labels in the corners they could reach.
  const lo = mapVelocity(VEL_MIN, p);
  const hi = mapVelocity(VEL_MAX, p);
  const chipH = 12;
  vizLabel(ctx, String(lo), box.x + 3, clamp(yOf(lo) - 2, box.y + 2 + 2 * chipH, box.y + box.h - 2), "left", "bottom");
  vizLabel(ctx, String(hi), box.x + box.w - 3, clamp(yOf(hi) - 2, box.y + chipH, box.y + box.h - 2 - chipH), "right", "bottom");
}

function drawMarkers(ctx: CanvasRenderingContext2D, box: VizBox, markers: readonly NoteMarker[], now: number): void {
  const { xOf, yOf } = axes(box);
  ctx.save();
  for (const m of markers) {
    ctx.globalAlpha = markerAlpha(m, now);
    vizDot(ctx, xOf(clamp(m.inVelocity, VEL_MIN, VEL_MAX)), yOf(clamp(m.outVelocity, VEL_MIN, VEL_MAX)), "marker");
  }
  ctx.restore();
}

function VelocityCurve({ nodeId, params }: { nodeId: number; params: VelocityParams }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hovered = useRef(false);
  // Read by the live draw, which outlives this render.
  const current = useRef(params);
  current.current = params;

  const { active, invalidate } = useNoteActivitySlot({
    nodeId,
    kind: "midiVelocity.markers",
    canvasRef,
    draw(ctx, box, markers, now) {
      drawMarkers(ctx, box, markers, now);
      if (hovered.current) drawLabels(ctx, box, current.current);
    },
  });

  const { scale, offset, min, max } = params;
  useEffect(() => invalidate(), [invalidate, scale, offset, min, max]);

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIZ_HEIGHT.standard}
      className="midi-velocity-node__curve"
      deps={[active, scale, offset, min, max]}
      hoverLabels={!active}
      onHoverChange={(over) => {
        hovered.current = over;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        drawStatic(ctx, box, params);
        if (hover && !active) drawLabels(ctx, box, params);
      }}
    />
  );
}

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function MidiVelocityNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const params: VelocityParams = {
    scale: byId(SCALE_PARAM_ID)?.value ?? 1,
    offset: byId(OFFSET_PARAM_ID)?.value ?? 0,
    min: byId(MIN_PARAM_ID)?.value ?? VEL_MIN,
    max: byId(MAX_PARAM_ID)?.value ?? VEL_MAX,
  };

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
        kind="midiVelocity"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`midi-velocity-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="midi-velocity-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Velocity" />
      </div>

      <div className="midi-velocity-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="midi-velocity-node__visualizer-wrap node-box__params">
        <VelocityCurve nodeId={nodeId} params={params} />
      </div>

      <div className="midi-velocity-node__params node-box__params">
        <ParamGroup title="Shape">
          {knob(byId(SCALE_PARAM_ID))}
          {knob(byId(OFFSET_PARAM_ID))}
        </ParamGroup>
        <ParamGroup title="Range">
          {knob(byId(MIN_PARAM_ID))}
          {knob(byId(MAX_PARAM_ID))}
        </ParamGroup>
      </div>
    </div>
  );
}

export const MidiVelocityNode = memo(MidiVelocityNodeImpl);
