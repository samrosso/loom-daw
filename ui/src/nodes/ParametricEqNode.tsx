/**
 * The Parametric EQ node — bespoke for the same reason FilterNode.tsx is: a
 * visualizer needs somewhere to draw. Same box, same visualizer styling as
 * Filter (audio-cyan response curve over a live spectrum), at 16rem.
 *
 * Below the graph, a row of 1..8 chips picks the band whose controls are
 * shown as ordinary ParamKnob rows; every band keeps all its params on the
 * backend (MIDI Learn, modulation, automation, presets), only one band's
 * rows are on screen at a time. Gain shows only for Bell/shelves and Slope
 * only for cuts — the same conditional-visibility precedent FilterNode's
 * Gain/Slope use.
 *
 * Graph interaction (through the same setParamValueLive/setParamValue pair
 * ParamKnob uses, so a drag is audible live and undo-tracked on release):
 *   - drag a handle: horizontal = Freq, vertical = Gain (Bell and shelves
 *     only; a cut or notch handle stays on the 0 dB line). Selects the band.
 *   - mouse wheel over the graph: Q of the hovered, else selected, band
 *   - double-click a handle: switch that band on/off
 * A diagonal drag commits Freq and Gain as two separate undo steps.
 *
 * The live overlay canvas sits above the node layer, so the graph is painted
 * there; the VizCanvas holds the grid and is the hit surface. Outside an
 * overlay (`active` false) the canvas draws the curve and handles itself.
 *
 * The response math is a frontend mirror of Source/Nodes/
 * ParametricEqProcessor.cpp's designBand(): the same RBJ biquads, the same
 * Butterworth cut cascades with the last section's Q scaled by Q/0.7071.
 * Same "no shared schema, replicate the formula" situation FilterNode.tsx
 * documents. Param ids mirror ParametricEqProcessor::bandParamId.
 */
import { memo, useLayoutEffect, useMemo, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { useGraphStore } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder, tokenColor } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, linePaths, screenPx, vizFreqGrid, vizFreqLabels, vizHLine, vizLabel, vizShape, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import { chipButtonClass } from "@/lib/buttonStyles";
import { autoGainCompensationDb } from "@/lib/autoGain";
import type { ParamFormat } from "@/lib/paramFormat";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const OUTPUT_GAIN_PARAM_ID = 1;
const AUTO_GAIN_PARAM_ID = 2;
const FIRST_BAND_PARAM_ID = 100;
const BAND_PARAM_STRIDE = 10;
const NUM_BANDS = 8;

const FIELD_ON = 0;
const FIELD_TYPE = 1;
const FIELD_FREQ = 2;
const FIELD_GAIN = 3;
const FIELD_Q = 4;
const FIELD_SLOPE = 5;

function bandParamId(band: number, field: number): number {
  return FIRST_BAND_PARAM_ID + band * BAND_PARAM_STRIDE + field;
}

// ParametricEqProcessor::BandType's declaration order.
const TYPE_BELL = 0;
const TYPE_LOW_SHELF = 1;
const TYPE_HIGH_SHELF = 2;
const TYPE_LOW_CUT = 3;
const TYPE_HIGH_CUT = 4;
// 5 = Notch, the fall-through case in designBand below.

// ParametricEqProcessor::Slope's declaration order.
const SLOPE_24 = 1;
const SLOPE_48 = 2;

const FREQ_MIN = 20;
const FREQ_MAX = 20000;
const Q_MIN = 0.1;
const Q_MAX = 18;
const GAIN_MIN = -24;
const GAIN_MAX = 24;

// About one viewBox unit per CSS px at the node's 16rem width.
const VIS_WIDTH = 236;
const VIS_HEIGHT = VIZ_HEIGHT.meter;
const VIS_MARGIN = 3;
const DB_RANGE = 24;
const CURVE_POINTS = 128;
const HANDLE_RADIUS = 3.5;
const HIT_RADIUS = 8;
const SAMPLE_RATE = 48000;

function isGainType(type: number): boolean {
  return type === TYPE_BELL || type === TYPE_LOW_SHELF || type === TYPE_HIGH_SHELF;
}

function isCutType(type: number): boolean {
  return type === TYPE_LOW_CUT || type === TYPE_HIGH_CUT;
}

const LOG_SPAN = Math.log(FREQ_MAX / FREQ_MIN);

function hzToX(hz: number): number {
  return (Math.log(Math.max(FREQ_MIN, Math.min(FREQ_MAX, hz)) / FREQ_MIN) / LOG_SPAN) * VIS_WIDTH;
}

function xToHz(x: number): number {
  return FREQ_MIN * Math.exp((Math.max(0, Math.min(VIS_WIDTH, x)) / VIS_WIDTH) * LOG_SPAN);
}

function dbToY(db: number): number {
  const clamped = Math.max(-DB_RANGE, Math.min(DB_RANGE, db));
  const t = (clamped + DB_RANGE) / (2 * DB_RANGE);
  return VIS_HEIGHT - VIS_MARGIN - t * (VIS_HEIGHT - 2 * VIS_MARGIN);
}

function yToDb(y: number): number {
  const t = (VIS_HEIGHT - VIS_MARGIN - y) / (VIS_HEIGHT - 2 * VIS_MARGIN);
  return t * 2 * DB_RANGE - DB_RANGE;
}

// --- designBand mirror (ParametricEqProcessor.cpp) ---

interface Section {
  b0: number;
  b1: number;
  b2: number;
  a1: number;
  a2: number;
}

const BUTTERWORTH_Q4 = [0.5411961, 1.30656296];
const BUTTERWORTH_Q8 = [0.50979558, 0.60134489, 0.89997622, 2.56291545];
const BUTTERWORTH_Q2 = 0.70710678;

function normalised(b0: number, b1: number, b2: number, a0: number, a1: number, a2: number): Section {
  return { b0: b0 / a0, b1: b1 / a0, b2: b2 / a0, a1: a1 / a0, a2: a2 / a0 };
}

function designBand(type: number, slope: number, freq: number, gainDb: number, q: number): Section[] {
  const f = Math.max(1, Math.min(SAMPLE_RATE * 0.45, freq));
  const qq = Math.max(0.025, q);
  const w0 = (2 * Math.PI * f) / SAMPLE_RATE;
  const cosW0 = Math.cos(w0);
  const sinW0 = Math.sin(w0);

  if (type === TYPE_BELL) {
    const A = Math.pow(10, gainDb / 40);
    const alpha = sinW0 / (2 * qq);
    return [normalised(1 + alpha * A, -2 * cosW0, 1 - alpha * A, 1 + alpha / A, -2 * cosW0, 1 - alpha / A)];
  }
  if (type === TYPE_LOW_SHELF || type === TYPE_HIGH_SHELF) {
    const A = Math.pow(10, gainDb / 40);
    const beta = (sinW0 * Math.sqrt(A)) / qq;
    const am1 = A - 1;
    const ap1 = A + 1;
    if (type === TYPE_LOW_SHELF)
      return [
        normalised(
          A * (ap1 - am1 * cosW0 + beta),
          2 * A * (am1 - ap1 * cosW0),
          A * (ap1 - am1 * cosW0 - beta),
          ap1 + am1 * cosW0 + beta,
          -2 * (am1 + ap1 * cosW0),
          ap1 + am1 * cosW0 - beta
        ),
      ];
    return [
      normalised(
        A * (ap1 + am1 * cosW0 + beta),
        -2 * A * (am1 + ap1 * cosW0),
        A * (ap1 + am1 * cosW0 - beta),
        ap1 - am1 * cosW0 + beta,
        2 * (am1 - ap1 * cosW0),
        ap1 - am1 * cosW0 - beta
      ),
    ];
  }
  if (isCutType(type)) {
    const table = slope === SLOPE_48 ? BUTTERWORTH_Q8 : slope === SLOPE_24 ? BUTTERWORTH_Q4 : null;
    const count = table ? table.length : 1;
    const out: Section[] = [];
    for (let s = 0; s < count; s++) {
      let sectionQ = table ? table[s] : qq;
      if (table && s === count - 1) sectionQ *= qq / BUTTERWORTH_Q2;
      const alpha = sinW0 / (2 * sectionQ);
      out.push(
        type === TYPE_LOW_CUT
          ? normalised((1 + cosW0) / 2, -(1 + cosW0), (1 + cosW0) / 2, 1 + alpha, -2 * cosW0, 1 - alpha)
          : normalised((1 - cosW0) / 2, 1 - cosW0, (1 - cosW0) / 2, 1 + alpha, -2 * cosW0, 1 - alpha)
      );
    }
    return out;
  }
  // Notch
  const alpha = sinW0 / (2 * qq);
  return [normalised(1, -2 * cosW0, 1, 1 + alpha, -2 * cosW0, 1 - alpha)];
}

function sectionsDb(sections: Section[], freqHz: number): number {
  const w = (2 * Math.PI * freqHz) / SAMPLE_RATE;
  const cosW = Math.cos(w);
  const cos2W = Math.cos(2 * w);
  const sinW = Math.sin(w);
  const sin2W = Math.sin(2 * w);
  let db = 0;
  for (const c of sections) {
    const numRe = c.b0 + c.b1 * cosW + c.b2 * cos2W;
    const numIm = -c.b1 * sinW - c.b2 * sin2W;
    const denRe = 1 + c.a1 * cosW + c.a2 * cos2W;
    const denIm = -c.a1 * sinW - c.a2 * sin2W;
    db += 10 * Math.log10(Math.max(1e-24, (numRe * numRe + numIm * numIm) / Math.max(1e-24, denRe * denRe + denIm * denIm)));
  }
  return db;
}

// --- band state ---

interface BandState {
  index: number;
  on: boolean;
  type: number;
  freq: number;
  gain: number;
  q: number;
  slope: number;
  params: {
    on?: ParamDescriptor;
    type?: ParamDescriptor;
    freq?: ParamDescriptor;
    gain?: ParamDescriptor;
    q?: ParamDescriptor;
    slope?: ParamDescriptor;
  };
}

function readBands(params: ParamDescriptor[]): BandState[] {
  const byId = new Map(params.map((p) => [p.id, p]));
  return Array.from({ length: NUM_BANDS }, (_, b) => {
    const get = (field: number) => byId.get(bandParamId(b, field));
    const on = get(FIELD_ON);
    const type = get(FIELD_TYPE);
    const freq = get(FIELD_FREQ);
    const gain = get(FIELD_GAIN);
    const q = get(FIELD_Q);
    const slope = get(FIELD_SLOPE);
    return {
      index: b,
      on: (on?.value ?? 0) >= 0.5,
      type: Math.round(type?.value ?? TYPE_BELL),
      freq: freq?.value ?? 1000,
      gain: gain?.value ?? 0,
      q: q?.value ?? 1,
      slope: Math.round(slope?.value ?? 0),
      params: { on, type, freq, gain, q, slope },
    };
  });
}

function bandKey(b: BandState): string {
  return `${b.on ? 1 : 0}|${b.type}|${b.freq}|${b.gain}|${b.q}|${b.slope}`;
}

// The combined response of every band that is on, dB per curve point. With
// Auto Gain on, shifted by the backend's static compensation
// (ParametricEqProcessor.h's Auto Gain DESIGN NOTE) so the plot shows what
// actually leaves the node.
function totalCurve(bands: BandState[], autoGain: boolean): number[] {
  const designs = bands.filter((b) => b.on).map((b) => designBand(b.type, b.slope, b.freq, b.gain, b.q));
  const at = (hz: number) => designs.reduce((db, sections) => db + sectionsDb(sections, hz), 0);
  const offset = autoGain ? autoGainCompensationDb(at) : 0;
  return Array.from({ length: CURVE_POINTS + 1 }, (_, i) => at(xToHz((i / CURVE_POINTS) * VIS_WIDTH)) + offset);
}

function handlePos(b: BandState): { x: number; y: number } {
  return { x: hzToX(b.freq), y: dbToY(isGainType(b.type) ? b.gain : 0) };
}

// Adjoining bars, one per analyzer band, same drawing as FilterNode.tsx's
// fillBands, in layout px.
function fillBands(ctx: CanvasRenderingContext2D, box: VizBox, bands: number[] | undefined): void {
  if (!bands || bands.length === 0) return;
  const bandW = box.w / bands.length;
  const gap = devicePx(ctx);
  const sy = box.h / VIS_HEIGHT;
  const usableH = (VIS_HEIGHT - 2 * VIS_MARGIN) * sy;
  const baseY = box.y + (VIS_HEIGHT - VIS_MARGIN) * sy;
  for (let i = 0; i < bands.length; i++) {
    const barH = Math.max(0, Math.min(1, bands[i])) * usableH;
    if (barH > 0) ctx.fillRect(box.x + i * bandW, baseY - barH, Math.max(gap, bandW - gap), barH);
  }
}

// The response curve and band handles, in layout px. Painted on the live
// overlay above the analyzer bars, or on the static canvas outside one.
// dB on the left edge, clear of the frequency labels along the bottom.
function eqLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  const y = (db: number) => box.y + (dbToY(db) / VIS_HEIGHT) * box.h;
  vizFreqLabels(ctx, box);
  vizLabel(ctx, "+12", box.x + 3, y(12) - 2, "left", "bottom");
  vizLabel(ctx, "0 dB", box.x + 3, y(0) - 2, "left", "bottom");
  vizLabel(ctx, "-12", box.x + 3, y(-12) - 2, "left", "bottom");
}

function paintResponse(
  ctx: CanvasRenderingContext2D,
  box: VizBox,
  curve: number[],
  bands: BandState[],
  selected: number,
  focus: number | null
): void {
  const sx = box.w / VIS_WIDTH;
  const sy = box.h / VIS_HEIGHT;
  const zeroY = box.y + dbToY(0) * sy;
  vizZeroLine(ctx, box, zeroY);
  const xy = new Float32Array(curve.length * 2);
  curve.forEach((db, i) => {
    xy[2 * i] = box.x + (i / CURVE_POINTS) * box.w;
    xy[2 * i + 1] = box.y + dbToY(db) * sy;
  });
  vizShape(ctx, "audio", linePaths(xy, zeroY), { fillAlpha: 0.2 });

  // Handles: neutral when on, hollow when off, the selected band in the
  // app's accent. The hovered or dragged one gets a ring.
  const s = screenPx(ctx);
  const onFill = tokenColor("neutral-300");
  const offStroke = tokenColor("neutral-500");
  const selectedColor = tokenColor("accent-500");
  const panel = tokenColor("neutral-950");
  for (const b of bands) {
    const p = handlePos(b);
    const x = box.x + p.x * sx;
    const y = box.y + p.y * sy;
    const isSelected = b.index === selected;
    ctx.beginPath();
    ctx.arc(x, y, HANDLE_RADIUS, 0, Math.PI * 2);
    if (b.on) {
      ctx.fillStyle = isSelected ? selectedColor : onFill;
      ctx.fill();
    } else {
      ctx.fillStyle = panel;
      ctx.fill();
      ctx.lineWidth = s;
      ctx.strokeStyle = isSelected ? selectedColor : offStroke;
      ctx.stroke();
    }
    if (b.index === focus) {
      ctx.lineWidth = s;
      ctx.strokeStyle = isSelected ? selectedColor : onFill;
      ctx.beginPath();
      ctx.arc(x, y, HANDLE_RADIUS + 2, 0, Math.PI * 2);
      ctx.stroke();
    }
  }
}

interface DragState {
  band: number;
  pointerId: number;
  startFreq: number;
  startGain: number;
  freq: number;
  gain: number;
  moved: boolean;
}

function EqGraph({
  nodeId,
  bands,
  autoGain,
  selected,
  onSelect,
}: {
  nodeId: number;
  bands: BandState[];
  autoGain: boolean;
  selected: number;
  onSelect: (band: number) => void;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const curveKey = `${bands.map(bandKey).join(";")}|${autoGain}`;
  const curve = useMemo(
    () => totalCurve(bands, autoGain),
    // curveKey stands for every band's six values and Auto Gain.
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [curveKey]
  );
  const hover = useRef<number | null>(null);
  const drag = useRef<DragState | null>(null);
  const wheelTimer = useRef(0);
  const wheelBands = useRef(new Set<number>());
  const drawn = useRef(0);
  const hovered = useRef(false);

  const graph = useGraphStore.getState;

  const toView = (e: { clientX: number; clientY: number }) => {
    const rect = canvasRef.current?.getBoundingClientRect();
    if (!rect || rect.width <= 0 || rect.height <= 0) return { x: 0, y: 0 };
    return { x: ((e.clientX - rect.left) / rect.width) * VIS_WIDTH, y: ((e.clientY - rect.top) / rect.height) * VIS_HEIGHT };
  };

  // Nearest handle within HIT_RADIUS, the selected band winning ties.
  const hitTest = (x: number, y: number): number | null => {
    let best: number | null = null;
    let bestDist = HIT_RADIUS;
    for (const b of bands) {
      const p = handlePos(b);
      const d = Math.hypot(p.x - x, p.y - y) - (b.index === selected ? 1 : 0);
      if (d <= bestDist) {
        best = b.index;
        bestDist = d;
      }
    }
    return best;
  };

  const { active, invalidate } = useLiveSlot({
    kind: "parametricEq.graph",
    sources: [{ channel: "eqSpectra", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();
      const spectrum = liveStore.get("eqSpectra", nodeId);
      drawn.current = spectrum?.length ?? 0;
      ctx.fillStyle = vizColor("audio", 0.2);
      fillBands(ctx, box, spectrum);
      // Under the curve, so the band handles stay on top.
      if (hovered.current) eqLabels(ctx, box);
      paintResponse(ctx, box, curve, bands, selected, drag.current?.band ?? hover.current);
    },
    debug: () => drawn.current,
  });

  useLayoutEffect(() => {
    invalidate();
  }, [curve, selected, bands, invalidate]);

  const setHover = (band: number | null) => {
    if (hover.current === band) return;
    hover.current = band;
    invalidate();
  };

  const onPointerDown = (e: React.PointerEvent<HTMLCanvasElement>) => {
    if (e.button !== 0) return;
    const { x, y } = toView(e);
    const hit = hitTest(x, y);
    if (hit === null) return;
    const b = bands[hit];
    onSelect(hit);
    drag.current = { band: hit, pointerId: e.pointerId, startFreq: b.freq, startGain: b.gain, freq: b.freq, gain: b.gain, moved: false };
    e.currentTarget.setPointerCapture(e.pointerId);
    e.stopPropagation();
  };

  const onPointerMove = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const d = drag.current;
    const { x, y } = toView(e);
    if (d === null || d.pointerId !== e.pointerId) {
      setHover(hitTest(x, y));
      return;
    }
    const b = bands[d.band];
    const freq = Math.max(FREQ_MIN, Math.min(FREQ_MAX, xToHz(x)));
    if (freq !== d.freq) {
      d.freq = freq;
      d.moved = true;
      graph().setParamValueLive(nodeId, bandParamId(d.band, FIELD_FREQ), freq);
    }
    if (isGainType(b.type)) {
      const gain = Math.max(GAIN_MIN, Math.min(GAIN_MAX, yToDb(y)));
      if (gain !== d.gain) {
        d.gain = gain;
        d.moved = true;
        graph().setParamValueLive(nodeId, bandParamId(d.band, FIELD_GAIN), gain);
      }
    }
  };

  const endDrag = async (e: React.PointerEvent<HTMLCanvasElement>) => {
    const d = drag.current;
    if (d === null || d.pointerId !== e.pointerId) return;
    drag.current = null;
    if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
    invalidate();
    if (!d.moved) return;
    if (d.freq !== d.startFreq) await graph().setParamValue(nodeId, bandParamId(d.band, FIELD_FREQ), d.freq);
    if (d.gain !== d.startGain) await graph().setParamValue(nodeId, bandParamId(d.band, FIELD_GAIN), d.gain);
  };

  const onDoubleClick = (e: React.MouseEvent<HTMLCanvasElement>) => {
    const { x, y } = toView(e);
    const hit = hitTest(x, y);
    if (hit === null) return;
    const next = bands[hit].on ? 0 : 1;
    graph().setParamValueLive(nodeId, bandParamId(hit, FIELD_ON), next);
    void graph().setParamValue(nodeId, bandParamId(hit, FIELD_ON), next);
  };

  // Wheel = Q of the hovered band, else the selected one. Live per tick, one
  // undo-tracked commit once the wheel has been still for a moment.
  const onWheel = (e: React.WheelEvent<HTMLCanvasElement>) => {
    const target = hover.current ?? selected;
    const b = bands[target];
    const next = Math.max(Q_MIN, Math.min(Q_MAX, b.q * Math.exp(-e.deltaY * 0.0015)));
    if (next === b.q) return;
    graph().setParamValueLive(nodeId, bandParamId(target, FIELD_Q), next);
    // Every band wheeled since the last commit gets one, so moving the
    // pointer to another band mid-gesture cannot strand the first one's Q
    // as a live-only preview.
    wheelBands.current.add(target);
    window.clearTimeout(wheelTimer.current);
    wheelTimer.current = window.setTimeout(() => {
      const params = useGraphStore.getState().nodes.find((n) => Number(n.id) === nodeId)?.data.params ?? [];
      for (const band of wheelBands.current) {
        const latest = params.find((p) => p.id === bandParamId(band, FIELD_Q));
        if (latest) void graph().setParamValue(nodeId, latest.id, latest.value);
      }
      wheelBands.current.clear();
    }, 350);
  };

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIS_HEIGHT}
      className="nodrag nowheel parametric-eq-node__visualizer"
      deps={[active, curve, bands, selected]}
      hoverLabels={!active}
      onHoverChange={(h) => {
        hovered.current = h;
        invalidate();
      }}
      draw={({ ctx, box, hover: over }) => {
        vizFreqGrid(ctx, box);
        const y = (db: number) => box.y + (dbToY(db) / VIS_HEIGHT) * box.h;
        vizHLine(ctx, box, y(12));
        vizHLine(ctx, box, y(-12));
        // Outside an overlay (an editor panel) the canvas draws the graph itself.
        if (active) return;
        if (over) eqLabels(ctx, box);
        paintResponse(ctx, box, curve, bands, selected, null);
      }}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={endDrag}
      onPointerCancel={endDrag}
      onPointerLeave={() => {
        if (drag.current === null) setHover(null);
      }}
      onDoubleClick={onDoubleClick}
      onWheel={onWheel}
    />
  );
}

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function ParametricEqNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const bands = useMemo(() => readBands(data.params), [data.params]);
  const outputGain = data.params.find((p) => p.id === OUTPUT_GAIN_PARAM_ID);
  const autoGainParam = data.params.find((p) => p.id === AUTO_GAIN_PARAM_ID);
  const autoGain = (autoGainParam?.value ?? 0) >= 0.5;
  // Starts on the first band that is on (band 1, a Low Cut, starts off).
  const [selectedBand, setSelectedBand] = useState(() => Math.max(0, bands.findIndex((b) => b.on)));
  const band = bands[selectedBand];

  // Short on-node names ("Freq" rather than "Band 3 Freq"): the chip row
  // says which band is shown. `format` keeps the readout independent of the
  // name lookup.
  const knob = (p: ParamDescriptor | undefined, name: string, format?: ParamFormat) =>
    p && (
      <ParamKnob
        nodeId={nodeId}
        paramId={p.id}
        name={name}
        value={p.value}
        rangeStart={p.rangeStart}
        rangeEnd={p.rangeEnd}
        resetValue={p.resetValue}
        stepped={p.stepped}
        logarithmic={p.logarithmic}
        mappedControlPort={p.mappedControlPort}
        kind="parametricEq"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
        format={format}
      />
    );

  return (
    <div className={`parametric-eq-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Parametric EQ" />
      </div>

      <div className="node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="node-box__params">
        <EqGraph nodeId={nodeId} bands={bands} autoGain={autoGain} selected={selectedBand} onSelect={setSelectedBand} />
      </div>

      <div className="node-box__params">
        <div className="parametric-eq-node__band-picker">
          {bands.map((b) => (
            <button
              key={b.index}
              type="button"
              title={`Band ${b.index + 1}${b.on ? "" : " (off)"}`}
              onClick={() => setSelectedBand(b.index)}
              className={chipButtonClass(
                selectedBand === b.index ? "selected" : "neutral",
                `parametric-eq-node__band-chip${b.on ? "" : " parametric-eq-node__band-chip--off"}`
              )}
            >
              {b.index + 1}
            </button>
          ))}
        </div>
        {knob(band.params.on, "On")}
        {knob(band.params.type, "Type")}
        {knob(band.params.freq, "Freq", "hz")}
        {isGainType(band.type) && knob(band.params.gain, "Gain", "db")}
        {knob(band.params.q, "Q", "number")}
        {isCutType(band.type) && knob(band.params.slope, "Slope")}
      </div>

      <div className="node-box__params">
        {knob(outputGain, "Output Gain", "db")}
        {knob(autoGainParam, "Auto Gain")}
      </div>
    </div>
  );
}

export const ParametricEqNode = memo(ParametricEqNodeImpl);
