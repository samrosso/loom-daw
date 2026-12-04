/**
 * The Spectrum view (the removed spec 2026-08-30-meter-node-views-design (git history)'s Phase 3, "Spectrum family") — 96 SVG bars (or, since Meter
 * node polish round 2, an optional filled curve — see SpectrumShape below)
 * over a log-frequency axis, sourced from MeterProcessor's own
 * SpectrumAnalyzer (Source/Nodes/Analysis/SpectrumAnalyzer.h), pushed at
 * ~30Hz as meter-node-update's optional `bands` field
 * (liveStore meterNodeState[id].bands), present only while this view is
 * active, whatever its shape. The Sono shape draws the same array as a
 * scrolling spectrogram (SpectrogramView.tsx).
 *
 * Same bar-layout convention FilterNode.tsx's own SpectrumBars already
 * establishes: bands are already log-spaced backend-side, so band i simply
 * occupies x [i/N, (i+1)/N] with no further log transform needed for the
 * bars themselves.
 *
 * SpectrumSlope, SpectrumHold, and (round 2) SpectrumShape
 * (kMeterSpectrumSlopeParamId/kMeterSpectrumHoldParamId/
 * kMeterSpectrumShapeParamId) are all purely frontend re-shapings of the
 * same already-pushed [0,1] band array, no backend DSP — same "the backend
 * already publishes it, the frontend just re-draws it" precedent
 * meterShared.tsx's Ballistics/createPeakHold already establish for the Level
 * view. Tilt is applied in dB space — undoing/redoing the backend's own
 * (db+100)/100 normalisation (bandValueToDb/dbToBandValue) — at
 * `slopeDbPerOctave * log2(freqHz / 1000)` relative to a 1kHz reference, the
 * standard spectral-tilt convention (so pink noise reads flat at 3dB/oct).
 *
 * SpectrumQuality (kMeterSpectrumQualityParamId) IS real backend behaviour
 * (selects which of MeterProcessor's two SpectrumAnalyzer instances feeds
 * `bands` — see that class's own comment) but is mirrored here as a plain
 * stepped select same as every other Meter select, since this component has
 * no reason to treat it differently from the purely-cosmetic ones above.
 *
 * The pointer readout (round 2) is frontend-only hover state — no push data
 * involved, just screen-fraction math against the same log-frequency/dB
 * axes the grid legend below already established.
 */
import { useLayoutEffect, useRef, useState } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, insideBorder, roundRectPath, tokenColor } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { linePaths, screenPx, vizBars, vizHLine, vizShape, vizVLine } from "@/lib/viz/vizDraw";
import { vizPalette } from "@/lib/viz/vizStyle";
import {
  CHANNEL_MODE_OPTIONS,
  channelModeFromIndex,
  QUALITY_OPTIONS,
  qualityFromIndex,
  useLazyRef,
  type MeterChannelMode,
  type MeterQuality,
} from "@/nodes/meterShared";
import { pitchName } from "@/nodes/pianoRollShared";
import { vizEdgeColor } from "@/lib/viz/vizStyle";
import { Switch } from "@/lib/Switch";
import { Select } from "@/lib/Select";
import { SpectrogramView } from "@/nodes/meter/SpectrogramView";
import type { MeterSession } from "@/nodes/meter/meterSession";

// Source/Graph/GraphTypes.h's kMeterSpectrumSlopeParamId — stepped index
// 0..3, in this exact order.
export const SPECTRUM_SLOPE_OPTIONS = [0, 3, 4.5, 6] as const;
export type SpectrumSlope = (typeof SPECTRUM_SLOPE_OPTIONS)[number];

export function spectrumSlopeFromIndex(index: number): SpectrumSlope {
  return SPECTRUM_SLOPE_OPTIONS[Math.round(index)] ?? SPECTRUM_SLOPE_OPTIONS[0];
}

// Source/Graph/GraphTypes.h's kMeterSpectrumShapeParamId — stepped index
// 0..2. Curve is the default (index 0) - a filled area under a line through
// each band's own top, instead of a discrete bar per band. Sono is the
// scrolling spectrogram (SpectrogramView.tsx), once a view of its own.
export const SPECTRUM_SHAPE_OPTIONS = ["Curve", "Bars", "Sono"] as const;
export type SpectrumShape = (typeof SPECTRUM_SHAPE_OPTIONS)[number];

export function spectrumShapeFromIndex(index: number): SpectrumShape {
  return SPECTRUM_SHAPE_OPTIONS[Math.round(index)] ?? SPECTRUM_SHAPE_OPTIONS[0];
}

// Source/Graph/GraphTypes.h's kMeterSpectrumSpeedParamId, stepped 0..2: how
// fast a band falls (MeterProcessor sets the analyzers' release, 0.35 / 1 /
// 3 s for 60 dB).
export const SPECTRUM_SPEED_OPTIONS = ["Fast", "Medium", "Slow"] as const;
export type SpectrumSpeed = (typeof SPECTRUM_SPEED_OPTIONS)[number];

export function spectrumSpeedFromIndex(index: number): SpectrumSpeed {
  return SPECTRUM_SPEED_OPTIONS[Math.round(index)] ?? SPECTRUM_SPEED_OPTIONS[0];
}

// kMeterSpectrumRangeParamId, stepped 0..2: the plot's floor, dB below 0.
export const SPECTRUM_RANGE_OPTIONS = [60, 80, 100] as const;
export type SpectrumRange = (typeof SPECTRUM_RANGE_OPTIONS)[number];

export function spectrumRangeFromIndex(index: number): SpectrumRange {
  return SPECTRUM_RANGE_OPTIONS[Math.round(index)] ?? SPECTRUM_RANGE_OPTIONS[2];
}

const FREQ_MIN = 20;
const FREQ_MAX = 20000;

// Full-grid legend (design: "Full grid"). Frequency decade ticks and dB
// guide lines, placed in the same [0,1] screen fractions the bars use: x is
// log-frequency across the width, y is the bar's own (db+100)/100
// normalisation read back out. Grid LINES live inside the stretched bars
// SVG (a horizontal/vertical line survives non-uniform scaling, text does
// not); the LABELS are an HTML overlay on top.
const FREQ_TICKS = [100, 1000, 10000] as const;
// A guide every 20 dB down to the range's floor (excluded), at most four.
const MAX_DB_LINES = 4;
function dbLines(range: SpectrumRange): number[] {
  const lines: number[] = [];
  for (let db = 0; db > -range && lines.length < MAX_DB_LINES; db -= 20) lines.push(db);
  return lines;
}

function freqFrac(hz: number): number {
  return Math.log(hz / FREQ_MIN) / Math.log(FREQ_MAX / FREQ_MIN);
}

// Inverse of freqFrac - a screen x-fraction back to Hz, for the pointer
// readout.
function hzFromFreqFrac(frac: number): number {
  return FREQ_MIN * Math.pow(FREQ_MAX / FREQ_MIN, frac);
}

function dbTopFrac(db: number, range: SpectrumRange): number {
  return -db / range; // db 0 -> 0 (top), db -range -> 1 (bottom)
}

// Inverse of dbTopFrac - a screen y-fraction back to dB, for the pointer
// readout.
function dbFromTopFrac(frac: number, range: SpectrumRange): number {
  return -frac * range;
}

function freqTickLabel(hz: number): string {
  return hz >= 1000 ? `${hz / 1000}k` : `${hz}`;
}

// Band i's own log-spaced center frequency — mirrors
// SpectrumAnalyzer::prepare's own 20Hz..min(20kHz,Nyquist) edge derivation
// closely enough for a tilt reference (this is a display convenience, not a
// sample-accurate readout of the live device's own Nyquist).
function bandFrequencyHz(index: number, bandCount: number): number {
  return FREQ_MIN * Math.pow(FREQ_MAX / FREQ_MIN, (index + 0.5) / bandCount);
}

// Inverse of MeterProcessor.cpp's/SpectrumAnalyzer.cpp's own
// `jlimit(0, 1, (db + 100) / 100)` band normalisation.
function bandValueToDb(value: number): number {
  return value * 100 - 100;
}

function dbToBandValue(db: number): number {
  return Math.max(0, Math.min(1, (db + 100) / 100));
}

// A band value (0..1 over -100..0 dB) as a height fraction over the range.
function toRange(value: number, range: SpectrumRange): number {
  return Math.max(0, Math.min(1, (bandValueToDb(value) + range) / range));
}

// The loudest band, refined by a parabola through it and its neighbours.
function spectrumPeak(bands: readonly number[]): { hz: number; db: number } | null {
  let best = 0;
  for (let i = 1; i < bands.length; i++) if (bands[i] > bands[best]) best = i;
  if (bands[best] <= 0) return null;
  const a = bands[best - 1] ?? bands[best];
  const b = bands[best];
  const c = bands[best + 1] ?? bands[best];
  const denom = a - 2 * b + c;
  const offset = denom === 0 ? 0 : Math.max(-0.5, Math.min(0.5, (0.5 * (a - c)) / denom));
  return { hz: bandFrequencyHz(best + offset, bands.length), db: bandValueToDb(b) };
}

function formatHz(hz: number): string {
  return hz >= 1000 ? `${(hz / 1000).toFixed(2)} kHz` : `${Math.round(hz)} Hz`;
}

function noteOf(hz: number): string {
  const midi = Math.round(69 + 12 * Math.log2(hz / 440));
  return midi >= 0 && midi <= 127 ? pitchName(midi) : "−";
}

function applySlope(bands: number[], slope: SpectrumSlope): number[] {
  if (slope === 0) return bands;
  return bands.map((v, i) => {
    const freqHz = bandFrequencyHz(i, bands.length);
    const tiltDb = slope * Math.log2(freqHz / 1000);
    return dbToBandValue(bandValueToDb(v) + tiltDb);
  });
}

// Peak-hold per band: snaps up instantly to a new higher value, holds, then
// falls — the array analogue of meterShared.tsx's createPeakHold, stepped once
// per new `bands` array (the ~30Hz push cadence), no rAF loop of its own.
function createSpectrumHold(holdMs = 1500, fallPerSec = 0.5) {
  let held: number[] = [];
  let heldAt: number[] = [];
  let lastTick = performance.now();

  return {
    /** Advances the held trace by one push and returns it. */
    step(bands: number[]): number[] {
      const now = performance.now();
      if (held.length !== bands.length) {
        // First call, or the band count changed (Quality switched): start over.
        held = bands.slice();
        heldAt = bands.map(() => now);
        lastTick = now;
        return held;
      }
      const dt = Math.max(0, (now - lastTick) / 1000);
      lastTick = now;
      held = bands.map((v, i) => {
        const prev = held[i] ?? v;
        if (v >= prev) {
          heldAt[i] = now;
          return v;
        }
        const at = heldAt[i] ?? now;
        if (now - at > holdMs) return Math.max(v, prev - fallPerSec * dt);
        return prev;
      });
      return held;
    },
    /** The trace as of the last step. */
    current: (): number[] => held,
    /** Forgets the trace, so the next step starts from the live bands. */
    reset(): void {
      held = [];
    },
  };
}

export function SpectrumView({
  nodeId,
  session,
  slope,
  hold,
  shape,
  quality,
  speed,
  range,
  channelMode,
  onSlopeChange,
  onHoldChange,
  onShapeChange,
  onQualityChange,
  onSpeedChange,
  onRangeChange,
  onChannelModeChange,
}: {
  nodeId: number;
  session: MeterSession;
  slope: SpectrumSlope;
  hold: boolean;
  shape: SpectrumShape;
  quality: MeterQuality;
  speed: SpectrumSpeed;
  range: SpectrumRange;
  channelMode: MeterChannelMode;
  onSlopeChange: (slope: SpectrumSlope) => void;
  onHoldChange: (hold: boolean) => void;
  onShapeChange: (shape: SpectrumShape) => void;
  onQualityChange: (quality: MeterQuality) => void;
  onSpeedChange: (speed: SpectrumSpeed) => void;
  onRangeChange: (range: SpectrumRange) => void;
  onChannelModeChange: (mode: MeterChannelMode) => void;
}) {
  const lines = dbLines(range);
  // Only whether bands exist at all is React state; the bands themselves are
  // painted on the live overlay over the static grid canvas, with no render
  // per tick. The legend labels sit ABOVE the data, so they are painted there
  // too (the spans stay in the DOM, hidden, to keep their boxes), and only
  // while the pointer is over the plot, like every visualizer's scale.
  const hasBands = useLiveSelector("meterNodeState", nodeId, (m) => (m?.bands?.length ?? 0) > 0);

  const canvasRef = useRef<HTMLCanvasElement>(null);
  const legendShown = useRef(false);
  const labelRefs = useRef<Array<HTMLSpanElement | null>>([]);
  // The peak readout: frequency, note, level.
  const peakRefs = useRef<Array<HTMLSpanElement | null>>([]);
  const s = useLazyRef(() => ({ hold: createSpectrumHold(), lastBands: null as number[] | null, bandCount: 0 }));

  const slot = useLiveSlot({
    kind: "meter.spectrum",
    sources: [{ channel: "meterNodeState", key: nodeId }],
    parts: () => [
      ...peakRefs.current.slice(0, 3),
      canvasRef.current,
      ...labelRefs.current.slice(0, MAX_DB_LINES + FREQ_TICKS.length),
    ],
    draw(ctx, [peakHz, peakNote, peakDb, plot, ...allLabels]) {
      const m = liveStore.get("meterNodeState", nodeId);
      const bands = m?.bands;
      // The loudest band of the raw spectrum (Mid in Mid/Side), no tilt.
      const peak = bands === undefined ? null : spectrumPeak(bands);
      drawTextIn(ctx, peakHz, peak === null ? "−" : formatHz(peak.hz));
      drawTextIn(ctx, peakNote, peak === null ? "−" : noteOf(peak.hz));
      drawTextIn(ctx, peakDb, peak === null ? "−" : peak.db.toFixed(1));
      const labels = [...allLabels.slice(0, lines.length), ...allLabels.slice(MAX_DB_LINES, MAX_DB_LINES + FREQ_TICKS.length)];
      const box = plot === undefined ? { x: 0, y: 0, w: 0, h: 0 } : insideBorder(plot);
      // Sono draws its own bitmap (SpectrogramView); nothing to paint here.
      if (shape === "Sono" || bands === undefined || bands.length === 0 || box.w <= 0) return;
      s.bandCount = bands.length;
      const tilted = applySlope(bands, slope).map((v) => toRange(v, range));
      const bandW = box.w / tilted.length;
      const yOf = (v: number) => box.y + box.h - Math.max(0, Math.min(1, v)) * box.h;
      const centers = (values: readonly number[]) => {
        const xy = new Float32Array(values.length * 2);
        values.forEach((v, i) => {
          xy[2 * i] = box.x + i * bandW + bandW / 2;
          xy[2 * i + 1] = yOf(v);
        });
        return xy;
      };

      ctx.save();
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();
      if (shape === "Bars") vizBars(ctx, box, tilted, "audio");
      else vizShape(ctx, "audio", linePaths(centers(tilted), box.y + box.h));

      // Mid/Side: Side as a second, unfilled line in the control colour.
      const side = m?.bandsSide;
      if (side !== undefined && side.length === bands.length) {
        ctx.strokeStyle = vizEdgeColor("control");
        ctx.lineWidth = screenPx(ctx);
        ctx.lineJoin = "round";
        ctx.stroke(linePaths(centers(applySlope(side, slope).map((v) => toRange(v, range))), null).line);
      }

      if (hold) {
        // Step once per new array; a redraw for a prop change reuses the held trace.
        const held = s.lastBands === bands ? s.hold.current() : s.hold.step(tilted);
        s.lastBands = bands;
        ctx.strokeStyle = vizPalette().marker;
        ctx.lineWidth = screenPx(ctx);
        ctx.lineJoin = "round";
        ctx.stroke(linePaths(centers(held), null).line);
      } else {
        // Off: the next time Hold is switched on it starts from the live bands.
        s.hold.reset();
        s.lastBands = null;
      }
      ctx.restore();

      // The legend, over the data: a translucent chip and the text, on hover.
      const radius = 2;
      if (legendShown.current) for (const label of labels) {
        if (label.w <= 0 || label.el === null) continue;
        ctx.fillStyle = tokenColor("neutral-950", 0.5);
        roundRectPath(ctx, label.x, label.y, label.w, label.h, radius);
        ctx.fill();
        drawTextIn(ctx, label, label.el.textContent ?? "", undefined, 2);
      }
    },
    debug: () => {
      const b = liveStore.get("meterNodeState", nodeId)?.bands;
      return b === undefined ? 0 : Math.round(b.reduce((a, v) => a + v, 0) * 1000);
    },
  });
  const { invalidate, remeasure } = slot;
  const overlayActive = slot.active;
  // The SVG and labels mount with the first bands, and a prop changes how the same bands are drawn.
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [slope, hold, shape, range, hasBands, remeasure, invalidate]);

  const plotRef = useRef<HTMLDivElement>(null);
  const [hover, setHover] = useState<{ xFrac: number; yFrac: number } | null>(null);

  function handlePointerMove(e: React.PointerEvent<HTMLDivElement>) {
    const rect = plotRef.current?.getBoundingClientRect();
    if (!rect || rect.width === 0 || rect.height === 0) return;
    if (!legendShown.current) {
      legendShown.current = true;
      invalidate();
    }
    setHover({
      xFrac: Math.min(1, Math.max(0, (e.clientX - rect.left) / rect.width)),
      yFrac: Math.min(1, Math.max(0, (e.clientY - rect.top) / rect.height)),
    });
  }

  const sono = shape === "Sono";
  return (
    <div className="meter-view">
      <div
        ref={plotRef}
        className="meter-view__plot"
        onPointerMove={handlePointerMove}
        onPointerLeave={() => {
          legendShown.current = false;
          invalidate();
          setHover(null);
        }}
      >
        {sono ? (
          <SpectrogramView nodeId={nodeId} session={session} />
        ) : !hasBands ? (
          <div className="meter-node__stub-view">
            <span className="meter-node__stub-view-note">No signal yet</span>
          </div>
        ) : (
          <>
            <VizCanvas
              ref={canvasRef}
              hoverLabels={false}
              deps={[range]}
              draw={({ ctx, box }) => {
                for (const db of lines) vizHLine(ctx, box, box.y + dbTopFrac(db, range) * box.h);
                for (const hz of FREQ_TICKS) vizVLine(ctx, box, box.x + freqFrac(hz) * box.w);
              }}
            />
            <div
              className={
                overlayActive || hover === null ? "spectrum-view__legend spectrum-view__legend--painted" : "spectrum-view__legend"
              }
            >
              {lines.map((db, i) => (
                <span
                  key={db}
                  ref={(el) => {
                    labelRefs.current[i] = el;
                  }}
                  className="spectrum-view__db-label"
                  style={{ top: `${dbTopFrac(db, range) * 100}%`, transform: db === 0 ? "none" : "translateY(-50%)" }}
                >
                  {db}
                </span>
              ))}
              {FREQ_TICKS.map((hz, i) => (
                <span
                  key={hz}
                  ref={(el) => {
                    labelRefs.current[MAX_DB_LINES + i] = el;
                  }}
                  className="spectrum-view__freq-label"
                  style={{ left: `${freqFrac(hz) * 100}%` }}
                >
                  {freqTickLabel(hz)}
                </span>
              ))}
            </div>
            {channelMode === "Mid/Side" && (
              <div className="spectrum-view__ms-legend" aria-hidden="true">
                <span className="spectrum-view__ms-mid">Mid</span>
                <span className="spectrum-view__ms-side">Side</span>
              </div>
            )}
            {hover && (
              <div className="meter-view__pointer">
                {Math.round(hzFromFreqFrac(hover.xFrac))} Hz · {dbFromTopFrac(hover.yFrac, range).toFixed(1)} dB
              </div>
            )}
          </>
        )}
      </div>
      <div className="meter-view__readout">
        {(["Peak", "Note", "dB"] as const).map((label, i) => (
          <div key={label} className="meter-view__stat">
            <span className="meter-view__stat-label">{label}</span>
            <span
              ref={(el) => {
                peakRefs.current[i] = el;
              }}
              className="meter-view__stat-value meter-view__stat-value--wide"
            />
          </div>
        ))}
      </div>
      <div className="meter-view__controls">
        <label className="advanced-db-meter__select-label">
          Shape
          <Select
            className="select--compact advanced-db-meter__select"
            value={SPECTRUM_SHAPE_OPTIONS.indexOf(shape)}
            options={SPECTRUM_SHAPE_OPTIONS.map((label, i) => ({ value: i, label: label }))}
            onChange={(v) => onShapeChange(spectrumShapeFromIndex(v))}
          />
        </label>
        {/* Slope and Hold reshape the curve; Sono has neither. */}
        {!sono && (
          <label className="advanced-db-meter__select-label">
            Slope
            <Select
              className="select--compact advanced-db-meter__select"
              value={SPECTRUM_SLOPE_OPTIONS.indexOf(slope)}
              options={SPECTRUM_SLOPE_OPTIONS.map((db, i) => ({ value: i, label: `${db} dB/oct` }))}
              onChange={(v) => onSlopeChange(spectrumSlopeFromIndex(v))}
            />
          </label>
        )}
        <label className="advanced-db-meter__select-label">
          Quality
          <Select
            className="select--compact advanced-db-meter__select"
            value={QUALITY_OPTIONS.indexOf(quality)}
            options={QUALITY_OPTIONS.map((label, i) => ({ value: i, label: label }))}
            onChange={(v) => onQualityChange(qualityFromIndex(v))}
          />
        </label>
        <label className="advanced-db-meter__select-label">
          Speed
          <Select
            className="select--compact advanced-db-meter__select"
            value={SPECTRUM_SPEED_OPTIONS.indexOf(speed)}
            options={SPECTRUM_SPEED_OPTIONS.map((label, i) => ({ value: i, label }))}
            onChange={(v) => onSpeedChange(spectrumSpeedFromIndex(v))}
          />
        </label>
        {!sono && (
          <label className="advanced-db-meter__select-label">
            Range
            <Select
              className="select--compact advanced-db-meter__select"
              value={SPECTRUM_RANGE_OPTIONS.indexOf(range)}
              options={SPECTRUM_RANGE_OPTIONS.map((db, i) => ({ value: i, label: `${db} dB` }))}
              onChange={(v) => onRangeChange(spectrumRangeFromIndex(v))}
            />
          </label>
        )}
        <label className="advanced-db-meter__select-label">
          Channels
          <Select
            className="select--compact advanced-db-meter__select"
            value={CHANNEL_MODE_OPTIONS.indexOf(channelMode)}
            options={CHANNEL_MODE_OPTIONS.map((label, i) => ({ value: i, label }))}
            onChange={(v) => onChannelModeChange(channelModeFromIndex(v))}
          />
        </label>
        {!sono && (
          <label className="meter-view__switch">
            <Switch checked={hold} onChange={onHoldChange} />
            Hold
          </label>
        )}
      </div>
    </div>
  );
}
