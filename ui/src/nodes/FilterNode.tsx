/**
 * The Filter node — bespoke component (not DeviceNode's generic path) for
 * the same reason LfoNode.tsx is: a visualizer needs somewhere to draw.
 * Where LFO's visualizer is a live, playhead-driven time-domain waveform,
 * Filter's is a static-per-settings frequency-response curve (gain in dB vs.
 * log-scaled Hz) — the standard EQ/filter display — redrawn purely from the
 * node's own current Cutoff/Resonance/Mode/Gain/Slope param values, with no
 * backend/live-data dependency (a filter's response curve only changes when
 * a param does).
 *
 * Behind that curve sits a low-resolution live spectrum analyzer drawn at
 * two points: the post-filter signal in bright cyan, over the pre-filter
 * signal in a darker cyan behind it. Each is FilterProcessor::spectrumBandCount
 * log-spaced bands, a [0, 1] normalized dB height with fall-off ballistics
 * already applied backend-side, pushed at ~30Hz (bridge.onFilterSpectrumUpdate
 * -> store.filterSpectra) exactly like CompressorNode's gain-reduction readout.
 * The band grid shares this visualizer's own log Hz axis (xToHz, 20..20000),
 * so band i simply occupies x [i/N, (i+1)/N]. Deliberately coarse (24 bands,
 * a 512-point FFT per point gated to one transform per ~512 samples) to keep
 * the cost negligible — see FilterProcessor.h's spectrum DESIGN NOTE.
 *
 * The math below is a frontend-only reimplementation of
 * Source/Nodes/FilterProcessor.cpp's own three DSP paths — juce::dsp::
 * StateVariableTPTFilter's analog-prototype magnitude response (cascaded per
 * Slope's stage count, see tptStageCount) for LowPass/HighPass/BandPass at
 * Slope12/Slope24, a genuine first-order analog-prototype response for
 * LowPass/HighPass at Slope6 (see firstOrderMagnitudeDb), and the RBJ Audio
 * EQ Cookbook biquad formulas (the same ones juce::dsp::IIR::Coefficients::
 * makeLowShelf/makeHighShelf/makePeakFilter use internally) for
 * LowShelf/HighShelf/Peak, which ignore Slope entirely. Same "no shared
 * schema, replicate the formula" situation ui/src/types.ts's own hand-sync
 * gotcha already documents for data shapes — this is the same thing for a
 * formula instead of a struct. Kept in small pure functions
 * (tptMagnitudeDb/firstOrderMagnitudeDb/biquadMagnitudeDb) rather than one
 * branching function so each stays checkable against its own JUCE source
 * directly.
 *
 * Param ids below are Source/Nodes/FilterProcessor.h's own constexpr ids,
 * hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts gotcha).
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

// FilterProcessor::Mode's declaration order (FilterProcessor.h).
const MODE_LOW_PASS = 0;
const MODE_HIGH_PASS = 1;
const MODE_BAND_PASS = 2;
const MODE_LOW_SHELF = 3;
const MODE_HIGH_SHELF = 4;

// FilterProcessor::Slope's declaration order (FilterProcessor.h) — only
// meaningful for Low/High/Band-pass, see this file's own conditional
// rendering and FilterProcessor.h's Slope DESIGN NOTE for what each step
// means per mode (Low/High-pass: first-order/1-stage/2-stage TPT;
// Band-pass: 1/2/4-stage TPT, always 6dB/oct per side per stage).
const SLOPE_6 = 0;
const SLOPE_12 = 1;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

const VIS_WIDTH = 176;
const VIS_HEIGHT = VIZ_HEIGHT.standard;
const VIS_MARGIN = 3;
const DB_RANGE = 24;   // +-24dB drawn range, matches Gain's own backend clamp (FilterProcessor::setParamValue)
const FREQ_MIN = 20;
const FREQ_MAX = 20000;
const CURVE_POINTS = 64;

// log-scaled Hz axis, matching every real EQ plot and Cutoff's own knob
// treatment (ParamDescriptor::logarithmic — see its own comment — already
// marks "Cutoff" logarithmic for the same perceptual reason).
function xToHz(x: number): number {
  const t = x / VIS_WIDTH;
  return FREQ_MIN * Math.pow(FREQ_MAX / FREQ_MIN, t);
}

function dbToY(db: number): number {
  const clamped = Math.max(-DB_RANGE, Math.min(DB_RANGE, db));
  const t = (clamped + DB_RANGE) / (2 * DB_RANGE);
  return VIS_HEIGHT - VIS_MARGIN - t * (VIS_HEIGHT - 2 * VIS_MARGIN);
}

// juce::dsp::StateVariableTPTFilter's magnitude response — derived from its
// own analog state-variable prototype (see the JUCE header's own reference
// to Vadim Zavalishin's TPT documentation), evaluated directly in the
// z-domain via the bilinear-equivalent g/twoR terms rather than a full
// pole-zero derivation, since only |H(f)| is needed here, never phase.
function tptMagnitudeDb(mode: number, cutoffHz: number, resonance: number, freqHz: number): number {
  const twoR = 1 / Math.max(0.05, resonance);
  // Normalized-frequency form of the TPT state-variable transfer function
  // (s = j*wRatio, wRatio = f/cutoff) — sampleRate drops out entirely once
  // expressed as a ratio to the driving frequency this way, so it's never
  // needed here (unlike the biquad path below, which does need a real
  // sample rate to place its w0 term).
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

// RBJ Audio EQ Cookbook biquad magnitude response — the same formulas
// juce::dsp::IIR::Coefficients::makeLowShelf/makeHighShelf/makePeakFilter
// implement (FilterProcessor.cpp calls those directly), evaluated here via
// the standard b0..a2 biquad transfer function at z = e^(j*2*pi*f/fs)
// instead of re-deriving |H| symbolically.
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

// First-order (6dB/oct) analog-prototype magnitude response — the same
// ratio-of-frequencies trick tptMagnitudeDb uses (s = freqHz/cutoffHz, no
// sample rate needed), for FilterProcessor's Slope6 Low/High-pass path
// (juce::dsp::IIR::Coefficients::makeFirstOrderLowPass/HighPass — a real
// single pole, not a cascade, so it needs its own formula rather than
// reusing tptMagnitudeDb's 2-pole one).
function firstOrderMagnitudeDb(mode: number, cutoffHz: number, freqHz: number): number {
  const s = freqHz / cutoffHz;
  const magSq = mode === MODE_LOW_PASS ? 1 / (1 + s * s) : (s * s) / (1 + s * s);
  return 10 * Math.log10(Math.max(1e-12, magSq));
}

// Cascaded stage count per Slope step — mirrors FilterProcessor.cpp's own
// activeTptStages/useFirstOrderLpHp derivation exactly (see FilterProcessor.h's
// Slope DESIGN NOTE for why Low/High-pass and Band-pass map differently).
// N identical cascaded stages multiply the linear magnitude by itself N
// times, i.e. add N times a single stage's dB — cascading is why this
// returns a stage count rather than a slope-specific formula.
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

// With Auto Gain on, the whole curve is shifted by the backend's static
// compensation (FilterProcessor.h's Auto Gain DESIGN NOTE), so the plot
// shows what actually leaves the node.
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

// One bar per band, the bands sharing the plot's log Hz axis, so band i
// spans x [i/N, (i+1)/N] of the box.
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

// The static canvas holds the frequency grid. The live low-res spectra are
// bars drawn on the overlay BEHIND the response curve (pre-filter first,
// post-filter over it), so the curve, the 0 dB line, the cutoff marker and
// the hover labels are painted there too, after the bars, rather than on
// the canvas where the bars would cover them.
// dB on the left edge, clear of the frequency labels along the bottom.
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
  // The curve and cutoff marker change with the node's own params.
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
        {/* Mode (two columns) and Auto Gain fill the first row, the knobs the second. */}
        {modeParam && <ParamKnob {...paramKnobProps(modeParam)} />}
        {autoGainParam && <ParamKnob {...paramKnobProps(autoGainParam)} />}
        {cutoffParam && <ParamKnob {...paramKnobProps(cutoffParam)} />}
        {resonanceParam && <ParamKnob {...paramKnobProps(resonanceParam)} />}
        {/* Slope only does anything on Low/High/Band-pass — see
            FilterProcessor::processBlock, which never reads it for the
            three shelf/peak modes — same conditional-visibility precedent
            as Gain just below, gated on the opposite condition. */}
        {!isShelfOrPeak && slopeParam && <ParamKnob {...paramKnobProps(slopeParam)} />}
        {/* Gain only does anything on the three shelf/peak modes — see
            FilterProcessor::processBlock, which never reads it for
            LowPass/HighPass/BandPass — so it's hidden rather than shown
            inert, same "one control, conditional visibility" precedent
            LfoNode.tsx's own Rate knob (Hz vs. division, gated on Sync)
            already established. */}
        {isShelfOrPeak && gainParam && <ParamKnob {...paramKnobProps(gainParam)} />}
      </div>
    </div>
  );
}

export const FilterNode = memo(FilterNodeImpl);
