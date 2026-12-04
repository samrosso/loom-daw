/**
 * The Saturation node: bespoke renderer, since the generic DeviceNode has
 * nowhere to draw a transfer curve. See Source/Nodes/SaturationProcessor.h.
 *
 * Top to bottom: Mode A, the transfer display, the main knobs, the Custom
 * curve's Edit button, then one chip strip toggling the Morph (Mode B,
 * Morph, Shape B) / Tone / Dynamics / Feedback / Crush / Stereo / Quality
 * sections. All start closed.
 *
 * The transfer curve is the backend's own (saturation-curve-update, 128
 * points): the frontend never re-implements shaper math. It changes only
 * when a shaping param moves, so it rides React state through useLiveValue.
 * The in/out meters, the peak dot and the Auto Gain readout change every
 * tick, so they are painted on the live overlay over DOM placeholders, the
 * same split CompressorNode's GainReductionMeter uses.
 *
 * Param ids are saturationShared.ts's PARAM, hand-synced with the header.
 */
import { memo, useRef, useState, type ReactNode } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { CollapsibleParamGroup, NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { chipButtonClass } from "@/lib/buttonStyles";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { fitPath, screenPx, vizCornerLabel, vizDot, vizHLine, vizShape, vizVLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizPalette } from "@/lib/viz/vizStyle";
import { liveStore } from "@/live/liveStore";
import { useLiveValue } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, insideBorder, tokenColor } from "@/live/overlay/slotStyle";
import { MODE_CUSTOM, PARAM } from "@/nodes/saturationShared";
import type { ParamDescriptor } from "@/types";

const VIS_WIDTH = 160;
const VIS_HEIGHT = VIZ_HEIGHT.standard;
const VIS_MARGIN = 6;
// The display's vertical span: the curve can reach +-2 once Bias moves it.
const VIS_RANGE = 1.25;
const METER_FLOOR_DB = -60;
// Per-tick fall of the drawn meters, in dB, so a peak reads for a moment.
const METER_FALL_DB = 1.5;

function visY(y: number): number {
  const amp = VIS_HEIGHT / 2 - VIS_MARGIN;
  return VIS_HEIGHT / 2 - (Math.max(-VIS_RANGE, Math.min(VIS_RANGE, y)) / VIS_RANGE) * amp;
}

function curvePath(curve: readonly number[]): string {
  if (curve.length < 2) return "";
  return curve
    .map((y, i) => `${i === 0 ? "M" : "L"}${((i / (curve.length - 1)) * VIS_WIDTH).toFixed(1)},${visY(y).toFixed(1)}`)
    .join(" ");
}

// The curve's value at input `x` in -1..+1, linear between its points.
function sampleCurve(curve: readonly number[], x: number): number {
  if (curve.length < 2) return 0;
  const pos = ((Math.max(-1, Math.min(1, x)) + 1) / 2) * (curve.length - 1);
  const i = Math.min(curve.length - 2, Math.floor(pos));
  const t = pos - i;
  return curve[i] * (1 - t) + curve[i + 1] * t;
}

function TransferDisplay({ nodeId }: { nodeId: number }) {
  const curve = useLiveValue("saturationCurves", nodeId);
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const inRef = useRef<HTMLDivElement>(null);
  const outRef = useRef<HTMLDivElement>(null);
  const autoGainRef = useRef<HTMLSpanElement>(null);
  const shown = useRef({ inDb: METER_FLOOR_DB, outDb: METER_FLOOR_DB });

  useLiveSlot({
    kind: "saturation.transfer",
    sources: [
      { channel: "saturationStates", key: nodeId },
      { channel: "saturationCurves", key: nodeId },
    ],
    parts: () => [canvasRef.current, inRef.current, outRef.current, autoGainRef.current],
    bleed: 4,
    onData() {
      const s = liveStore.get("saturationStates", nodeId);
      const toDb = (v: number) => (v > 0 ? Math.max(METER_FLOOR_DB, 20 * Math.log10(v)) : METER_FLOOR_DB);
      const hold = shown.current;
      hold.inDb = Math.max(toDb(s?.inputPeak ?? 0), hold.inDb - METER_FALL_DB);
      hold.outDb = Math.max(toDb(s?.outputPeak ?? 0), hold.outDb - METER_FALL_DB);
    },
    draw(ctx, [vis, inTrack, outTrack, autoGain]) {
      const s = liveStore.get("saturationStates", nodeId);
      const hold = shown.current;
      const fill = (track: typeof inTrack, db: number, color: string) => {
        if (track.w <= 0) return;
        const f = Math.max(0, Math.min(1, (db - METER_FLOOR_DB) / -METER_FLOOR_DB));
        ctx.fillStyle = color;
        ctx.fillRect(track.x, track.y + track.h * (1 - f), track.w, track.h * f);
      };
      fill(inTrack, hold.inDb, tokenColor("cyan-400", 0.85));
      fill(outTrack, hold.outDb, hold.outDb > -0.1 ? tokenColor("red-500") : tokenColor("emerald-400", 0.85));

      // The input peak as a dot on the curve, positive side.
      const points = liveStore.get("saturationCurves", nodeId);
      const peak = s?.inputPeak ?? 0;
      const box = insideBorder(vis);
      if (points && box.w > 0 && peak > 1.0e-4) {
        const x = Math.min(1, peak);
        const px = box.x + ((x + 1) / 2) * box.w;
        const py = box.y + (visY(sampleCurve(points, x)) / VIS_HEIGHT) * box.h;
        vizDot(ctx, px, py, "marker");
      }

      const ag = s?.autoGainDb ?? 0;
      drawTextIn(ctx, autoGain, `AG ${ag >= 0 ? "+" : ""}${ag.toFixed(1)} dB`);
    },
    debug: () => shown.current,
  });

  return (
    <div className="saturation-node__transfer">
      <div ref={inRef} className="saturation-node__meter" title="Input peak, after Input Gain" />
      <div className="saturation-node__vis-column">
        {/* Fixed height, stretched to the column width: the geometry
            stretches, the strokes stay crisp. */}
        <VizCanvas
          ref={canvasRef}
          height={VIS_HEIGHT}
          className="saturation-node__vis"
          deps={[curve]}
          draw={({ ctx, box, hover }) => {
            const p = vizPalette();
            vizHLine(ctx, box, box.y + box.h / 2);
            vizVLine(ctx, box, box.x + box.w / 2);
            // Identity: what the signal would do with no saturation.
            ctx.save();
            ctx.strokeStyle = p.markerSoft;
            ctx.lineWidth = screenPx(ctx);
            ctx.setLineDash([3 * screenPx(ctx), 3 * screenPx(ctx)]);
            ctx.stroke(fitPath(`M0,${visY(-1)} L${VIS_WIDTH},${visY(1)}`, VIS_WIDTH, VIS_HEIGHT, box));
            ctx.restore();
            if (curve) vizShape(ctx, "audio", { line: fitPath(curvePath(curve), VIS_WIDTH, VIS_HEIGHT, box) });
            if (!hover) return;
            vizCornerLabel(ctx, box, "OUT", "tr");
            vizCornerLabel(ctx, box, "IN", "br");
          }}
        />
        <span ref={autoGainRef} className="saturation-node__auto-gain" />
      </div>
      <div ref={outRef} className="saturation-node__meter" title="Output peak" />
    </div>
  );
}

// A two-way stepped param (L/R vs M/S, IIR vs FIR) as a pair of chips.
// ParamKnob would render it as a checkbox, which says on/off, not A/B.
function ChoiceChips({ nodeId, param, labels }: { nodeId: number; param: ParamDescriptor; labels: readonly string[] }) {
  const [local, setLocal] = useState<number | null>(null);
  const value = local ?? Math.round(param.value);
  const choose = async (v: number) => {
    if (v === value) return;
    setLocal(v);
    const graph = useGraphStore.getState();
    graph.setParamValueLive(nodeId, param.id, v);
    await graph.setParamValue(nodeId, param.id, v);
    setLocal(null);
  };
  return (
    <ParamCell name={param.name} span={2}>
      <div className="param-chips">
        {labels.map((label, i) => (
          <button
            key={label}
            type="button"
            onClick={() => void choose(i)}
            aria-pressed={value === i}
            className={chipButtonClass(value === i ? "selected" : "neutral")}
          >
            {label}
          </button>
        ))}
      </div>
    </ParamCell>
  );
}

function LatencyReadout({ nodeId }: { nodeId: number }) {
  const latencyMs = useLiveValue("saturationStates", nodeId)?.latencyMs ?? 0;
  return (
    <div className="saturation-node__latency" title="Latency this node reports to the graph">
      Latency {latencyMs > 0 ? `${latencyMs.toFixed(2)} ms` : "none"}
    </div>
  );
}

function SaturationNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const isCustom = (paramId: number) => Math.round(byId(paramId)?.value ?? 0) === MODE_CUSTOM;
  const customA = isCustom(PARAM.modeA);
  const customB = isCustom(PARAM.modeB);

  const knob = (paramId: number, disabled = false) => {
    const p = byId(paramId);
    return (
      p && (
        <ParamKnob
          nodeId={nodeId}
          paramId={p.id}
          name={p.name}
          value={p.value}
          rangeStart={p.rangeStart}
          rangeEnd={p.rangeEnd}
          resetValue={p.resetValue}
          stepped={p.stepped}
          logarithmic={p.logarithmic}
          mappedControlPort={p.mappedControlPort}
          kind="saturation"
          exposedToGroup={p.exposedToGroup}
          canExposeToGroup={data.parentGroupId !== 0}
          disabled={disabled}
        />
      )
    );
  };
  const chips = (paramId: number, labels: readonly string[]) => {
    const p = byId(paramId);
    return p && <ChoiceChips nodeId={nodeId} param={p} labels={labels} />;
  };

  return (
    <div className={`saturation-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="saturation-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Saturation" />
      </div>

      <div className="saturation-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="saturation-node__body node-box__params">
        <div className="saturation-node__modes saturation-node__modes--single">{knob(PARAM.modeA)}</div>

        <TransferDisplay nodeId={nodeId} />

        <div className="saturation-node__knobs param-grid">
          {knob(PARAM.drive)}
          {knob(PARAM.bias)}
          {knob(PARAM.shapeA, customA)}
          {knob(PARAM.mix)}
          {knob(PARAM.outputGain)}
          {knob(PARAM.autoGain)}
          {knob(PARAM.inputGain)}
        </div>

        {(customA || customB) && (
          <button
            type="button"
            onClick={() => openNodeEditor(nodeId, "saturation")}
            className={chipButtonClass("neutral", "saturation-node__edit-button")}
            title="Draw the Custom transfer curve"
          >
            Edit Curve
          </button>
        )}

        {(
          [
            {
              // Hidden by default: Morph at 0 means Mode B is inert.
              title: "Morph",
              content: (
                <>
                  {knob(PARAM.modeB)}
                  {knob(PARAM.morph)}
                  {knob(PARAM.shapeB, customB)}
                </>
              ),
            },
            {
              title: "Tone",
              content: (
                <>
                  {knob(PARAM.emphasis)}
                  {knob(PARAM.emphasisFreq)}
                  {knob(PARAM.tone)}
                  {knob(PARAM.lowKeep)}
                </>
              ),
            },
            {
              title: "Dynamics",
              content: (
                <>
                  {knob(PARAM.dynamics)}
                  {knob(PARAM.response)}
                  {knob(PARAM.sag)}
                  {knob(PARAM.gate)}
                </>
              ),
            },
            {
              title: "Feedback",
              content: (
                <>
                  {knob(PARAM.feedback)}
                  {knob(PARAM.feedbackTone)}
                </>
              ),
            },
            { title: "Crush", content: knob(PARAM.crushRate) },
            {
              title: "Stereo",
              content: (
                <>
                  {chips(PARAM.stereoMode, ["L/R", "M/S"])}
                  {knob(PARAM.spread)}
                </>
              ),
            },
            {
              title: "Quality",
              content: (
                <>
                  {knob(PARAM.oversampling)}
                  {chips(PARAM.osFilter, ["IIR", "FIR"])}
                  <LatencyReadout nodeId={nodeId} />
                </>
              ),
            },
          ] satisfies { title: string; content: ReactNode }[]
        ).map(({ title, content }) => (
          <CollapsibleParamGroup key={title} nodeId={nodeId} title={title}>
            {content}
          </CollapsibleParamGroup>
        ))}
      </div>
    </div>
  );
}

export const SaturationNode = memo(SaturationNodeImpl);
