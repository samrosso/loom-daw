/**
 * Drawing helpers in layout px. One call fits canvas and overlay.
 * Hairlines snap using the context's own transform.
 */
import {
  VIZ_FILL_ALPHA,
  VIZ_STROKE_SCREEN_PX,
  VIZ_WAVE_PEAK_ALPHA,
  vizColor,
  vizEdgeColor,
  vizLabelFont,
  vizPalette,
  type VizSignal,
} from "@/lib/viz/vizStyle";

export interface VizBox {
  x: number;
  y: number;
  w: number;
  h: number;
}

/** Layout px per device pixel under the context's current transform. */
export function devicePx(ctx: CanvasRenderingContext2D): number {
  const a = Math.abs(ctx.getTransform().a);
  return a > 0 ? 1 / a : 1;
}

/** Layout px per screen px, for zoom independent strokes. */
export function screenPx(ctx: CanvasRenderingContext2D): number {
  return devicePx(ctx) * (window.devicePixelRatio || 1);
}

/** Centers `v` in its device pixel, along x or y. */
function snap(ctx: CanvasRenderingContext2D, v: number, axis: "x" | "y"): number {
  const t = ctx.getTransform();
  const scale = axis === "x" ? t.a : t.d;
  const offset = axis === "x" ? t.e : t.f;
  if (scale === 0) return v;
  return (Math.floor(v * scale + offset) + 0.5 - offset) / scale;
}

/**
 * Maps a viewBox path into `box`. Geometry stretches, stroke does not.
 */
export function fitPath(d: string | Path2D, viewW: number, viewH: number, box: VizBox): Path2D {
  const src = typeof d === "string" ? new Path2D(d) : d;
  const out = new Path2D();
  out.addPath(src, new DOMMatrix([box.w / viewW, 0, 0, box.h / viewH, box.x, box.y]));
  return out;
}

/** A hairline across the box at `y`. */
export function vizHLine(ctx: CanvasRenderingContext2D, box: VizBox, y: number, color = vizPalette().grid, dash?: number[]): void {
  const yy = snap(ctx, y, "y");
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = devicePx(ctx);
  if (dash) ctx.setLineDash(dash);
  ctx.beginPath();
  ctx.moveTo(box.x, yy);
  ctx.lineTo(box.x + box.w, yy);
  ctx.stroke();
  ctx.restore();
}

/** A hairline down the box at `x`. */
export function vizVLine(ctx: CanvasRenderingContext2D, box: VizBox, x: number, color = vizPalette().grid, dash?: number[]): void {
  const xx = snap(ctx, x, "x");
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = devicePx(ctx);
  if (dash) ctx.setLineDash(dash);
  ctx.beginPath();
  ctx.moveTo(xx, box.y);
  ctx.lineTo(xx, box.y + box.h);
  ctx.stroke();
  ctx.restore();
}

/** The 0 V or 0 dB line, brighter than grid. */
export function vizZeroLine(ctx: CanvasRenderingContext2D, box: VizBox, y: number): void {
  vizHLine(ctx, box, y, vizPalette().zero);
}

/** A neutral marker line. `width` is in screen px. */
export function vizMarker(
  ctx: CanvasRenderingContext2D,
  box: VizBox,
  x: number,
  opts: { soft?: boolean; dash?: number[]; width?: number; color?: string } = {}
): void {
  const p = vizPalette();
  const w = (opts.width ?? 1) * screenPx(ctx);
  ctx.save();
  ctx.strokeStyle = opts.color ?? (opts.soft ? p.markerSoft : p.marker);
  ctx.lineWidth = w;
  if (opts.dash) ctx.setLineDash(opts.dash.map((v) => v * screenPx(ctx)));
  const xx = opts.width === undefined || opts.width === 1 ? snap(ctx, x, "x") : x;
  ctx.beginPath();
  ctx.moveTo(xx, box.y);
  ctx.lineTo(xx, box.y + box.h);
  ctx.stroke();
  ctx.restore();
}

/** `area` filled flat, `line` stroked on top. Either may be omitted. */
export function vizShape(
  ctx: CanvasRenderingContext2D,
  signal: VizSignal,
  shape: { line?: Path2D; area?: Path2D },
  opts: { fillAlpha?: number; edgeAlpha?: number } = {}
): void {
  if (shape.area) {
    ctx.fillStyle = vizColor(signal, opts.fillAlpha ?? VIZ_FILL_ALPHA);
    ctx.fill(shape.area);
  }
  if (shape.line) {
    ctx.save();
    ctx.strokeStyle = vizEdgeColor(signal);
    if (opts.edgeAlpha !== undefined) ctx.globalAlpha *= opts.edgeAlpha;
    ctx.lineWidth = VIZ_STROKE_SCREEN_PX * screenPx(ctx);
    ctx.lineJoin = "round";
    ctx.lineCap = "round";
    ctx.stroke(shape.line);
    ctx.restore();
  }
}

/** Flat x,y pairs as a line, plus area to `baseY`. */
export function linePaths(xy: ArrayLike<number>, baseY: number | null): { line: Path2D; area?: Path2D } {
  const line = new Path2D();
  const n = Math.floor(xy.length / 2);
  for (let i = 0; i < n; i++) (i === 0 ? line.moveTo(xy[0], xy[1]) : line.lineTo(xy[2 * i], xy[2 * i + 1]));
  if (baseY === null || n === 0) return { line };
  const area = new Path2D(line);
  area.lineTo(xy[2 * (n - 1)], baseY);
  area.lineTo(xy[0], baseY);
  area.closePath();
  return { line, area };
}

/** A small round handle on a curve. */
export function vizDot(ctx: CanvasRenderingContext2D, x: number, y: number, color: VizSignal | "marker"): void {
  const s = screenPx(ctx);
  ctx.save();
  ctx.fillStyle = color === "marker" ? vizPalette().marker : vizEdgeColor(color);
  ctx.beginPath();
  ctx.arc(x, y, 2.5 * s, 0, Math.PI * 2);
  ctx.fill();
  ctx.restore();
}

/** Darkens a span the node never plays. */
export function vizShade(ctx: CanvasRenderingContext2D, box: VizBox, x0: number, x1: number): void {
  if (x1 <= x0) return;
  ctx.fillStyle = vizPalette().shade;
  ctx.fillRect(x0, box.y, x1 - x0, box.h);
}

/**
 * A hover label on a translucent chip.
 * Over live data, the live slot paints it last.
 */
export function vizLabel(
  ctx: CanvasRenderingContext2D,
  text: string,
  x: number,
  y: number,
  align: CanvasTextAlign = "left",
  baseline: CanvasTextBaseline = "top"
): void {
  ctx.save();
  ctx.font = vizLabelFont();
  ctx.textAlign = align;
  ctx.textBaseline = baseline;
  const m = ctx.measureText(text);
  const padX = 2;
  const padY = 1;
  ctx.fillStyle = vizPalette().chip;
  ctx.beginPath();
  ctx.roundRect(
    x - m.actualBoundingBoxLeft - padX,
    y - m.fontBoundingBoxAscent - padY,
    m.actualBoundingBoxLeft + m.actualBoundingBoxRight + 2 * padX,
    m.fontBoundingBoxAscent + m.fontBoundingBoxDescent + 2 * padY,
    2
  );
  ctx.fill();
  ctx.fillStyle = vizPalette().label;
  ctx.fillText(text, x, y);
  ctx.restore();
}

/** Labels placed just inside a box's corners or edges. */
export function vizCornerLabel(
  ctx: CanvasRenderingContext2D,
  box: VizBox,
  text: string,
  corner: "tl" | "tr" | "bl" | "br"
): void {
  const pad = 3;
  const x = corner[1] === "l" ? box.x + pad : box.x + box.w - pad;
  const y = corner[0] === "t" ? box.y + 2 : box.y + box.h - 2;
  vizLabel(ctx, text, x, y, corner[1] === "l" ? "left" : "right", corner[0] === "t" ? "top" : "bottom");
}

export interface WaveformOpts {
  signal?: VizSignal;
  /** Overrides the signal color, say with a track color. */
  color?: string;
  /** Linear gain applied to every peak before drawing. */
  gain?: number;
  /** Vertical inset in layout px, for full scale peaks. */
  margin?: number;
  /** Fractional bucket range to draw. Default all. */
  from?: number;
  to?: number;
  /** Per bucket RMS, a brighter core inside peaks. */
  rms?: ArrayLike<number>;
  /** Body only and dimmer, for bypassed or muted sources. */
  dim?: boolean;
}

/**
 * One min to max column per device pixel. No outline:
 * a stroke smears transients. `rms` adds a brighter core.
 */
export function vizWaveform(
  ctx: CanvasRenderingContext2D,
  box: VizBox,
  minPeaks: ArrayLike<number>,
  maxPeaks: ArrayLike<number>,
  opts: WaveformOpts = {}
): void {
  const n = Math.min(minPeaks.length, maxPeaks.length);
  if (n === 0 || box.w <= 0 || box.h <= 0) return;
  const signal = opts.signal ?? "audio";
  const gain = opts.gain ?? 1;
  const from = Math.max(0, opts.from ?? 0);
  const to = Math.min(n, opts.to ?? n);
  if (to <= from) return;

  // Device pixels keep each column one pixel wide.
  const t = ctx.getTransform();
  const sx = t.a;
  const sy = t.d;
  const left = Math.round(box.x * sx + t.e);
  const right = Math.round((box.x + box.w) * sx + t.e);
  const cols = right - left;
  if (cols <= 0) return;
  const mid = (box.y + box.h / 2) * sy + t.f;
  const amp = (box.h / 2 - (opts.margin ?? 2)) * sy;
  const clamp1 = (v: number) => (v > 1 ? 1 : v < -1 ? -1 : v);
  const span = (to - from) / cols;

  ctx.save();
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  const own = opts.color;
  const baseAlpha = ctx.globalAlpha;
  if (own !== undefined) {
    ctx.fillStyle = own;
    ctx.globalAlpha = baseAlpha * (opts.dim ? 0.2 : VIZ_WAVE_PEAK_ALPHA);
  } else {
    ctx.fillStyle = vizColor(signal, opts.dim ? 0.2 : VIZ_WAVE_PEAK_ALPHA);
  }
  const rmsCol = opts.rms ? new Float32Array(cols) : null;
  for (let c = 0; c < cols; c++) {
    const a = from + c * span;
    let i0 = Math.floor(a);
    let i1 = Math.floor(a + span);
    if (i1 <= i0) i1 = i0 + 1;
    if (i0 >= n) i0 = n - 1;
    if (i1 > n) i1 = n;
    let mn = Infinity;
    let mx = -Infinity;
    let sq = 0;
    for (let i = i0; i < i1; i++) {
      const lo = minPeaks[i];
      const hi = maxPeaks[i];
      if (lo < mn) mn = lo;
      if (hi > mx) mx = hi;
      if (rmsCol && opts.rms) sq += opts.rms[i] * opts.rms[i];
    }
    if (rmsCol) rmsCol[c] = Math.sqrt(sq / (i1 - i0));
    const y0 = Math.floor(mid - clamp1(mx * gain) * amp);
    const y1 = Math.ceil(mid - clamp1(mn * gain) * amp);
    ctx.fillRect(left + c, y0, 1, Math.max(1, y1 - y0));
  }
  ctx.globalAlpha = baseAlpha;
  if (rmsCol && !opts.dim) {
    ctx.fillStyle = own ?? vizEdgeColor(signal);
    for (let c = 0; c < cols; c++) {
      const r = clamp1(rmsCol[c] * gain) * amp;
      if (r < 0.5) continue;
      ctx.fillRect(left + c, Math.floor(mid - r), 1, Math.max(1, Math.ceil(2 * r)));
    }
  }
  ctx.restore();
}

/** The audible range every frequency plot spans, log-scaled. */
export const VIZ_FREQ_MIN = 20;
export const VIZ_FREQ_MAX = 20000;

const FREQ_LOG_SPAN = Math.log(VIZ_FREQ_MAX / VIZ_FREQ_MIN);

/** 0..1 along the shared log axis. Unclamped. */
export function freqFraction(hz: number): number {
  return Math.log(hz / VIZ_FREQ_MIN) / FREQ_LOG_SPAN;
}

/** Inverse of freqFraction. */
export function freqAtFraction(t: number): number {
  return VIZ_FREQ_MIN * Math.exp(t * FREQ_LOG_SPAN);
}

/** A frequency's x on the shared log axis. */
export function freqX(box: VizBox, hz: number): number {
  return box.x + freqFraction(hz) * box.w;
}

const FREQ_DECADES: ReadonlyArray<[number, string]> = [
  [100, "100"],
  [1000, "1k"],
  [10000, "10k"],
];

/** Decade lines at 100 Hz, 1 kHz and 10 kHz. */
export function vizFreqGrid(ctx: CanvasRenderingContext2D, box: VizBox): void {
  for (const [hz] of FREQ_DECADES) vizVLine(ctx, box, freqX(box, hz));
}

/** Decade hover labels at the bottom, flipping sides on overflow. */
export function vizFreqLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  ctx.save();
  ctx.font = vizLabelFont();
  for (const [hz, text] of FREQ_DECADES) {
    const x = freqX(box, hz);
    const fits = x + 5 + ctx.measureText(text).width <= box.x + box.w - 2;
    vizLabel(ctx, text, fits ? x + 3 : x - 3, box.y + box.h - 2, fits ? "left" : "right", "bottom");
  }
  ctx.restore();
}

/** Bottom anchored bars, values 0..1. `edge` adds the lighter top. */
export function vizBars(
  ctx: CanvasRenderingContext2D,
  box: VizBox,
  levels: ArrayLike<number>,
  signal: VizSignal,
  opts: { alpha?: number; edge?: boolean } = {}
): void {
  const n = levels.length;
  if (n === 0 || box.w <= 0 || box.h <= 0) return;
  const gap = devicePx(ctx);
  const barW = box.w / n;
  const edgeH = devicePx(ctx);
  const fill = vizColor(signal, opts.alpha ?? 0.5);
  const edge = opts.edge === false ? null : vizEdgeColor(signal);
  for (let i = 0; i < n; i++) {
    const h = box.h * Math.max(0, Math.min(1, levels[i]));
    if (h <= 0) continue;
    const x = box.x + i * barW;
    const w = Math.max(gap, barW - gap);
    ctx.fillStyle = fill;
    ctx.fillRect(x, box.y + box.h - h, w, h);
    if (edge !== null) {
      ctx.fillStyle = edge;
      ctx.fillRect(x, box.y + box.h - h, w, edgeH);
    }
  }
}
