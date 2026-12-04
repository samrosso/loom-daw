/**
 * Filter node with a static frequency response curve.
 * A coarse live spectrum sits behind it, ~30Hz.
 * Band i spans `x [i/N, (i+1)/N]`, log axis.
 *
 * The math reimplements FilterProcessor.cpp's DSP paths.
 * TPT, first-order and RBJ biquad stay separate functions.
 * So each is checkable against JUCE source.
 *
 * Param ids are hand-synced with FilterProcessor.h.
 */
import { memo, useLayoutEffect, useMemo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, freqX, linePaths, vizFreqGrid, vizFreqLabels, vizHLine, vizLabel, vizMarker, vizShape, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import { autoGainCompensationDb } from "@/lib/autoGain";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const CUTOFF_PARAM_ID = 1;
const RESONANCE_PARAM_ID = 2;
const MODE_PARAM_ID = 3;
const GAIN_PARAM_ID = 4;
const SLOPE_PARAM_ID = 5;
const AUTO_GAIN_PARAM_ID = 6;

// FilterProcessor::Mode order.
const MODE_LOW_PASS = 0;
const MODE_HIGH_PASS = 1;
const MODE_BAND_PASS = 2;
const MODE_LOW_SHELF = 3;
const MODE_HIGH_SHELF = 4;

// FilterProcessor::Slope order. Only for LP/HP/BP.
const SLOPE_6 = 0;
const SLOPE_12 = 1;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.standard;
const VIS_MARGIN = 3;
const DB_RANGE = 24;   // +-24dB, matches the backend Gain clamp
const FREQ_MIN = 20;
const FREQ_MAX = 20000;
const CURVE_POINTS = 64;

// Log Hz axis, like Cutoff's knob.
function xToHz(x: number): number {
  const t = x / VIS_WIDTH;
  return FREQ_MIN * Math.pow(FREQ_MAX / FREQ_MIN, t);
}

function dbToY(db: number): number {
  const clamped = Math.max(-DB_RANGE, Math.min(DB_RANGE, db));
  const t = (clamped + DB_RANGE) / (2 * DB_RANGE);
  return VIS_HEIGHT - VIS_MARGIN - t * (VIS_HEIGHT - 2 * VIS_MARGIN);
}

// Magnitude of juce::dsp::StateVariableTPTFilter's analog prototype.
function tptMagnitudeDb(mode: number, cutoffHz: number, resonance: number, freqHz: number): number {
  const twoR = 1 / Math.max(0.05, resonance);
  // Using f/cutoff ratios removes sampleRate entirely.
  const s = freqHz / cutoffHz;
  const denomRe = 1 - s * s;
  const denomIm = twoR * s;
  const denomMagSq = denomRe * denomRe + denomIm * denomIm;

  let numRe: number;
  let numIm: number;
  if (mode === MODE_LOW_PASS) {
    numRe = 1;
    numIm = 0;
  } else if (mode === MODE_HIGH_PASS) {
    numRe = -s * s;
    numIm = 0;
  } else {
    // Band-pass
    numRe = 0;
    numIm = s;
  }
  const numMagSq = numRe * numRe + numIm * numIm;
  const magSq = numMagSq / Math.max(1e-12, denomMagSq);
  return 10 * Math.log10(Math.max(1e-12, magSq));
}

// RBJ cookbook biquad magnitude, as JUCE's shelf/peak coefficients.
function biquadMagnitudeDb(mode: number, cutoffHz: number, q: number, gainDb: number, freqHz: number, sampleRate: number): number {
  const A = Math.pow(10, gainDb / 40);
  const w0 = (2 * Math.PI * cutoffHz) / sampleRate;
  const cosW0 = Math.cos(w0);
  const sinW0 = Math.sin(w0);
  const alpha = sinW0 / (2 * q);

  let b0: number, b1: number, b2: number, a0: number, a1: number, a2: number;

  if (mode === MODE_LOW_SHELF) {
    const sqrtA2alpha = 2 * Math.sqrt(A) * alpha;
    b0 = A * (A + 1 - (A - 1) * cosW0 + sqrtA2alpha);
    b1 = 2 * A * (A - 1 - (A + 1) * cosW0);
    b2 = A * (A + 1 - (A - 1) * cosW0 - sqrtA2alpha);
    a0 = A + 1 + (A - 1) * cosW0 + sqrtA2alpha;
    a1 = -2 * (A - 1 + (A + 1) * cosW0);
    a2 = A + 1 + (A - 1) * cosW0 - sqrtA2alpha;
  } else if (mode === MODE_HIGH_SHELF) {
    const sqrtA2alpha = 2 * Math.sqrt(A) * alpha;
    b0 = A * (A + 1 + (A - 1) * cosW0 + sqrtA2alpha);
    b1 = -2 * A * (A - 1 + (A + 1) * cosW0);
    b2 = A * (A + 1 + (A - 1) * cosW0 - sqrtA2alpha);
    a0 = A + 1 - (A - 1) * cosW0 + sqrtA2alpha;
    a1 = 2 * (A - 1 - (A + 1) * cosW0);
    a2 = A + 1 - (A - 1) * cosW0 - sqrtA2alpha;
  } else {
    // Peak
    b0 = 1 + alpha * A;
    b1 = -2 * cosW0;
    b2 = 1 - alpha * A;
    a0 = 1 + alpha / A;
    a1 = -2 * cosW0;
    a2 = 1 - alpha / A;
  }

  b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0;

  const w = (2 * Math.PI * freqHz) / sampleRate;
  const cosW = Math.cos(w);
  const cos2W = Math.cos(2 * w);
  const sinW = Math.sin(w);
  const sin2W = Math.sin(2 * w);

  const numRe = b0 + b1 * cosW + b2 * cos2W;
  const numIm = -b1 * sinW - b2 * sin2W;
  const denRe = 1 + a1 * cosW + a2 * cos2W;
  const denIm = -a1 * sinW - a2 * sin2W;

  const numMagSq = numRe * numRe + numIm * numIm;
  const denMagSq = denRe * denRe + denIm * denIm;
  return 10 * Math.log10(Math.max(1e-12, numMagSq / Math.max(1e-12, denMagSq)));
}

// 6dB/oct single pole, for Slope6 LP/HP.
function firstOrderMagnitudeDb(mode: number, cutoffHz: number, freqHz: number): number {
  const s = freqHz / cutoffHz;
  const magSq = mode === MODE_LOW_PASS ? 1 / (1 + s * s) : (s * s) / (1 + s * s);
  return 10 * Math.log10(Math.max(1e-12, magSq));
}

// Stage count per Slope, mirroring activeTptStages in FilterProcessor.cpp.
// N identical stages add N times the dB.
function tptStageCount(mode: number, slope: number): number {
  const isLowOrHighPass = mode === MODE_LOW_PASS || mode === MODE_HIGH_PASS;
  if (isLowOrHighPass) return slope === SLOPE_6 ? 0 : slope === SLOPE_12 ? 1 : 2;
  return slope === SLOPE_6 ? 1 : slope === SLOPE_12 ? 2 : 4;
}

function responseDb(mode: number, cutoffHz: number, resonance: number, gainDb: number, slope: number, freqHz: number): number {
  if (mode <= MODE_BAND_PASS) {
    const isLowOrHighPass = mode === MODE_LOW_PASS || mode === MODE_HIGH_PASS;
    if (isLowOrHighPass && slope === SLOPE_6) return firstOrderMagnitudeDb(mode, cutoffHz, freqHz);
    return tptStageCount(mode, slope) * tptMagnitudeDb(mode, cutoffHz, resonance, freqHz);
  }
  return biquadMagnitudeDb(mode, cutoffHz, resonance, gainDb, freqHz, 48000);
}

// Auto Gain shifts the curve like the backend does.
function responsePoints(mode: number, cutoffHz: number, resonance: number, gainDb: number, slope: number, autoGain: boolean): Array<[number, number]> {
  const at = (hz: number) => responseDb(mode, cutoffHz, resonance, gainDb, slope, hz);
  const offset = autoGain ? autoGainCompensationDb(at) : 0;
  const points: Array<[number, number]> = [];
  for (let i = 0; i <= CURVE_POINTS; i++) {
    const x = (i / CURVE_POINTS) * VIS_WIDTH;
    points.push([x, dbToY(at(xToHz(x)) + offset)]);
  }
  return points;
}

// Band i spans `x [i/N, (i+1)/N]`.
function fillBands(ctx: CanvasRenderingContext2D, box: VizBox, bands: number[] | undefined): void {
  if (!bands || bands.length === 0) return;
  const bandW = box.w / bands.length;
  const gap = devicePx(ctx);
  const baseY = box.y + box.h - (VIS_MARGIN / VIS_HEIGHT) * box.h;
  const usableH = box.h * (1 - (2 * VIS_MARGIN) / VIS_HEIGHT);
  for (let i = 0; i < bands.length; i++) {
    const barH = Math.max(0, Math.min(1, bands[i])) * usableH;
    if (barH > 0) ctx.fillRect(box.x + i * bandW, baseY - barH, Math.max(gap, bandW - gap), barH);
  }
}

// Spectra draw behind the curve on the overlay.
// So curve and labels paint there too.
// dB labels left, clear of frequency labels.
function filterLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  const y = (db: number) => box.y + (dbToY(db) / VIS_HEIGHT) * box.h;
  vizFreqLabels(ctx, box);
  vizLabel(ctx, "+12", box.x + 3, y(12) - 2, "left", "bottom");
  vizLabel(ctx, "0 dB", box.x + 3, y(0) - 2, "left", "bottom");
  vizLabel(ctx, "-12", box.x + 3, y(-12) - 2, "left", "bottom");
}

function FilterVisualizer({
  nodeId,
  mode,
  cutoffHz,
  resonance,
  gainDb,
  slope,
  autoGain,
}: {
  nodeId: number;
  mode: number;
  cutoffHz: number;
  resonance: number;
  gainDb: number;
  slope: number;
  autoGain: boolean;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const curveKey = `${mode}|${cutoffHz}|${resonance}|${gainDb}|${slope}|${autoGain}`;
  const curve = useMemo(
    () => responsePoints(mode, cutoffHz, resonance, gainDb, slope, autoGain),
    // curveKey stands for the six inputs.
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [curveKey]
  );
  const drawn = useRef(0);
  const hovered = useRef(false);

  const { active, invalidate } = useLiveSlot({
    kind: "filter.spectrum",
    sources: [{ channel: "filterSpectra", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();
      const spectra = liveStore.get("filterSpectra", nodeId);
      drawn.current = spectra?.output.length ?? 0;
      ctx.fillStyle = vizColor("audio", 0.12);
      fillBands(ctx, box, spectra?.input);
      ctx.fillStyle = vizColor("audio", 0.28);
      fillBands(ctx, box, spectra?.output);

      const sx = box.w / VIS_WIDTH;
      const sy = box.h / VIS_HEIGHT;
      vizZeroLine(ctx, box, box.y + dbToY(0) * sy);
      vizMarker(ctx, box, freqX(box, cutoffHz), { soft: true, dash: [2, 2] });
      const xy = new Float32Array(curve.length * 2);
      curve.forEach(([x, y], i) => {
        xy[2 * i] = box.x + x * sx;
        xy[2 * i + 1] = box.y + y * sy;
      });
      vizShape(ctx, "audio", linePaths(xy, box.y + box.h), { fillAlpha: 0.2 });
      if (hovered.current) filterLabels(ctx, box);
    },
    debug: () => drawn.current,
  });
  // Curve and marker follow node params.
  useLayoutEffect(() => {
    invalidate();
  }, [curve, cutoffHz, invalidate]);

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIS_HEIGHT}
      className="filter-node__visualizer"
      deps={[active]}
      hoverLabels={!active}
      onHoverChange={(h) => {
        hovered.current = h;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        vizFreqGrid(ctx, box);
        vizHLine(ctx, box, box.y + (dbToY(12) / VIS_HEIGHT) * box.h);
        vizHLine(ctx, box, box.y + (dbToY(-12) / VIS_HEIGHT) * box.h);
        if (hover && !active) filterLabels(ctx, box);
      }}
    />
  );
}

function FilterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const cutoffParam = byId(CUTOFF_PARAM_ID);
  const resonanceParam = byId(RESONANCE_PARAM_ID);
  const modeParam = byId(MODE_PARAM_ID);
  const gainParam = byId(GAIN_PARAM_ID);
  const slopeParam = byId(SLOPE_PARAM_ID);
  const autoGainParam = byId(AUTO_GAIN_PARAM_ID);
  const mode = Math.round(modeParam?.value ?? MODE_LOW_PASS);
  const isShelfOrPeak = mode >= MODE_LOW_SHELF;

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
    kind: "filter",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  return (
    <div className={`filter-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="filter-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Filter" />
      </div>

      <div className="filter-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="filter-node__visualizer-wrap node-box__params">
        <FilterVisualizer
          nodeId={nodeId}
          mode={mode}
          cutoffHz={cutoffParam?.value ?? 1000}
          resonance={resonanceParam?.value ?? 0.7071}
          gainDb={isShelfOrPeak ? gainParam?.value ?? 0 : 0}
          slope={Math.round(slopeParam?.value ?? SLOPE_12)}
          autoGain={(autoGainParam?.value ?? 0) >= 0.5}
        />
      </div>

      <div className="filter-node__params node-box__params">
        {/* Mode and Auto Gain first row, knobs second. */}
        {modeParam && <ParamKnob {...paramKnobProps(modeParam)} />}
        {autoGainParam && <ParamKnob {...paramKnobProps(autoGainParam)} />}
        {cutoffParam && <ParamKnob {...paramKnobProps(cutoffParam)} />}
        {resonanceParam && <ParamKnob {...paramKnobProps(resonanceParam)} />}
        {/* The backend ignores Slope for shelf/peak modes. */}
        {!isShelfOrPeak && slopeParam && <ParamKnob {...paramKnobProps(slopeParam)} />}
        {/* Gain only applies to shelf/peak modes. */}
        {isShelfOrPeak && gainParam && <ParamKnob {...paramKnobProps(gainParam)} />}
      </div>
    </div>
  );
}

export const FilterNode = memo(FilterNodeImpl);
