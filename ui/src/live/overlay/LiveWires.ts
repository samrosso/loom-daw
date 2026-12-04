/**
 * Wire level glow on one canvas UNDER the nodes.
 * Per-wire stroke and drop-shadow writes cost 17 versus 60 fps.
 * SVG paths stay static and draw on top.
 * Same color, so they read as one swelling wire.
 * Nodes cover glows naturally. Framework-free.
 */
import { liveStore } from "@/live/liveStore";
import { BEAT_WIRES, cancelBeat, markBeatDrew, requestBeat } from "@/live/frameBeat";
import type { FlowStoreLike } from "@/live/overlay/LiveOverlay";

const BASE_STROKE_WIDTH = 2;
const MAX_EXTRA_STROKE_WIDTH = 4;
const MAX_GLOW_BLUR = 6;
const MAX_GLOW_OPACITY = 0.5;
// Fewer steps, fewer redraws. 16 looks smooth.
const LEVEL_QUANTIZE_STEPS = 16;
const GLOW_MIN_LEVEL = 0.12;
// Each layer is a full GPU path stroke.
// Per 5s: 6 layers cost 1.6s GPU, 3 cost 0.5s.
// 2 showed visible bands.
const HALO_LAYERS = 3;
const HALO_LAYER_ALPHA = 0.25;
// Farthest paint from the centerline, in flow units.
const MAX_PAINT_REACH = (BASE_STROKE_WIDTH + MAX_EXTRA_STROKE_WIDTH + 2 * MAX_GLOW_BLUR) / 2 + 1;
// Partial redraws clearing more than this become full.
const PARTIAL_MAX_AREA_SHARE = 0.5;

/**
 * Not lowered while still: resizing clears the canvas.
 * It would reallocate on every pan or zoom.
 */
export const WIRES_DPR_CAP = Infinity;

export interface WireSpec {
  edgeId: number;
  /** The wire's SVG path data, in flow coordinates. */
  d: string;
  /** Plain 6-digit hex, the wire's own color. */
  color: string;
  /** Settings' wire visualizer intensity multiplier. */
  intensity: number;
  /** True while splice or delete preview owns the look. */
  suppressed: boolean;
}

/** Axis-aligned box: flow units or CSS pixels. */
interface Box {
  x0: number;
  y0: number;
  x1: number;
  y1: number;
}

interface Wire {
  spec: WireSpec;
  path: Path2D;
  pathD: string;
  /** Control-point box in flow units, cached with path. */
  bounds: Box;
  raw: number;
  level: number;
  unsub: () => void;
}

const UNBOUNDED: Box = { x0: -Infinity, y0: -Infinity, x1: Infinity, y1: Infinity };

/**
 * Bounds from control points, which contain the curve.
 * Non-M/C/L/Z paths are unbounded and never culled.
 */
function pathBounds(d: string): Box {
  if (/[^MCLZ\d\s.,eE+-]/.test(d)) return UNBOUNDED;
  const nums = d.match(/-?\d*\.?\d+(?:e[-+]?\d+)?/gi);
  if (nums === null || nums.length < 2 || nums.length % 2 !== 0) return UNBOUNDED;
  const box: Box = { x0: Infinity, y0: Infinity, x1: -Infinity, y1: -Infinity };
  for (let i = 0; i < nums.length; i += 2) {
    const x = Number(nums[i]);
    const y = Number(nums[i + 1]);
    if (x < box.x0) box.x0 = x;
    if (x > box.x1) box.x1 = x;
    if (y < box.y0) box.y0 = y;
    if (y > box.y1) box.y1 = y;
  }
  return Number.isFinite(box.x0 + box.y0 + box.x1 + box.y1) ? box : UNBOUNDED;
}

/** True when the wire's widest paint meets screen rect `r`. */
function wireTouches(wire: Wire, tr: [number, number, number], r: Box): boolean {
  const z = tr[2];
  const reach = MAX_PAINT_REACH * z;
  const b = wire.bounds;
  return (
    b.x1 * z + tr[0] + reach > r.x0 &&
    b.x0 * z + tr[0] - reach < r.x1 &&
    b.y1 * z + tr[1] + reach > r.y0 &&
    b.y0 * z + tr[1] - reach < r.y1
  );
}

function hexToRgba(hex: string, alpha: number): string {
  const r = parseInt(hex.slice(1, 3), 16);
  const g = parseInt(hex.slice(3, 5), 16);
  const b = parseInt(hex.slice(5, 7), 16);
  return `rgba(${r}, ${g}, ${b}, ${alpha})`;
}

function quantize(raw: number, intensity: number, steps: number): number {
  return Math.round(Math.min(1, Math.max(0, raw * intensity)) * steps) / steps;
}

export interface WireHandle {
  update(spec: WireSpec): void;
  dispose(): void;
}

export class LiveWires {
  private canvas: HTMLCanvasElement | null = null;
  private ctx: CanvasRenderingContext2D | null = null;
  private flow: FlowStoreLike | null = null;
  private unsubFlow: (() => void) | null = null;
  private observer: ResizeObserver | null = null;
  private wires = new Map<number, Wire>();
  // True while a frameBeat request for this canvas is pending.
  private queued = false;
  // Full redraw needed: first paint, resize, wire changes.
  private dirty = true;
  // Level-only changes allow a partial repaint.
  private changed = new Set<Wire>();
  private dprCap = WIRES_DPR_CAP;
  private cssW = 0;
  private cssH = 0;
  private dpr = 1;
  private lastTransform: [number, number, number] = [NaN, NaN, NaN];
  private frames = 0;
  // Runtime-tunable for perf experiments.
  private haloLayers = HALO_LAYERS;
  private steps = LEVEL_QUANTIZE_STEPS;

  tune(opts: { haloLayers?: number; steps?: number }): void {
    if (opts.haloLayers !== undefined) this.haloLayers = opts.haloLayers;
    if (opts.steps !== undefined) this.steps = opts.steps;
    for (const w of this.wires.values()) w.level = quantize(w.raw, w.spec.intensity, this.steps);
    this.dirty = true;
    this.drawNow();
  }

  attach(canvas: HTMLCanvasElement, flow: FlowStoreLike): void {
    this.detach();
    this.canvas = canvas;
    this.flow = flow;
    this.ctx = canvas.getContext("2d");
    this.unsubFlow = flow.subscribe(() => this.schedule());
    this.observer = new ResizeObserver(() => {
      this.resize();
      this.dirty = true;
      this.drawNow();
    });
    this.observer.observe(canvas);
    this.resize();
    this.dirty = true;
    this.schedule();
  }

  detach(): void {
    this.unschedule();
    this.unsubFlow?.();
    this.unsubFlow = null;
    this.observer?.disconnect();
    this.observer = null;
    this.canvas = null;
    this.ctx = null;
    this.flow = null;
  }

  dispose(): void {
    this.detach();
    for (const w of Array.from(this.wires.values())) w.unsub();
    this.wires.clear();
  }

  setDprCap(cap: number): void {
    this.dprCap = cap > 0 ? cap : Infinity;
    this.resize();
    this.dirty = true;
    this.drawNow();
  }

  private resize(): void {
    const canvas = this.canvas;
    if (canvas === null) return;
    this.cssW = canvas.clientWidth;
    this.cssH = canvas.clientHeight;
    this.dpr = Math.min(window.devicePixelRatio || 1, this.dprCap);
    const w = Math.max(1, Math.round(this.cssW * this.dpr));
    const h = Math.max(1, Math.round(this.cssH * this.dpr));
    if (canvas.width !== w) canvas.width = w;
    if (canvas.height !== h) canvas.height = h;
  }

  register(spec: WireSpec): WireHandle {
    const wire: Wire = {
      spec,
      path: new Path2D(spec.d),
      pathD: spec.d,
      bounds: pathBounds(spec.d),
      raw: liveStore.get("edgeLevels", spec.edgeId) ?? 0,
      level: 0,
      unsub: () => {},
    };
    wire.level = quantize(wire.raw, spec.intensity, this.steps);
    wire.unsub = liveStore.subscribe("edgeLevels", spec.edgeId, () => {
      wire.raw = liveStore.get("edgeLevels", spec.edgeId) ?? 0;
      const level = quantize(wire.raw, wire.spec.intensity, this.steps);
      // Same quantized level: nothing new to paint.
      if (level === wire.level) return;
      wire.level = level;
      this.changed.add(wire);
      this.schedule();
    });
    this.wires.set(spec.edgeId, wire);
    this.dirty = true;
    this.schedule();
    return {
      update: (next) => {
        wire.spec = next;
        if (next.d !== wire.pathD) {
          wire.pathD = next.d;
          wire.path = new Path2D(next.d);
          wire.bounds = pathBounds(next.d);
        }
        wire.level = quantize(wire.raw, next.intensity, this.steps);
        this.dirty = true;
        this.schedule();
      },
      dispose: () => {
        wire.unsub();
        this.changed.delete(wire);
        this.wires.delete(spec.edgeId);
        this.dirty = true;
        this.schedule();
      },
    };
  }

  private schedule(): void {
    if (this.queued || this.canvas === null) return;
    this.queued = true;
    requestBeat(BEAT_WIRES, this.onBeat);
  }

  private unschedule(): void {
    if (!this.queued) return;
    this.queued = false;
    cancelBeat(BEAT_WIRES, this.onBeat);
  }

  private onBeat = (): void => {
    this.queued = false;
    this.drawNow();
  };

  private drawNow(): void {
    const ctx = this.ctx;
    const flow = this.flow;
    if (ctx === null || flow === null || this.canvas === null) return;
    this.unschedule();
    if (this.cssW <= 0) {
      this.resize();
      if (this.cssW <= 0) return;
    }
    const tr = flow.getState().transform;
    const moved = tr[0] !== this.lastTransform[0] || tr[1] !== this.lastTransform[1] || tr[2] !== this.lastTransform[2];
    if (!moved && !this.dirty && this.changed.size === 0) return;
    this.lastTransform = [tr[0], tr[1], tr[2]];

    // Level-only changes repaint just those wires' area.
    let region: Box | null = null;
    if (!moved && !this.dirty) {
      const r = this.changedRegion(tr);
      if (r === "none") {
        this.changed.clear();
        return;
      }
      region = r === "full" ? null : r;
    }
    this.dirty = false;
    this.changed.clear();
    this.frames++;
    markBeatDrew();

    const dpr = this.dpr;
    const view: Box = { x0: 0, y0: 0, x1: this.cssW, y1: this.cssH };
    const area = region ?? view;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    if (region !== null) {
      // Clip too, or crossing wires double up outside.
      ctx.save();
      ctx.beginPath();
      ctx.rect(region.x0, region.y0, region.x1 - region.x0, region.y1 - region.y0);
      ctx.clip();
      ctx.clearRect(region.x0, region.y0, region.x1 - region.x0, region.y1 - region.y0);
    } else {
      ctx.clearRect(0, 0, this.cssW, this.cssH);
    }
    // Flow coordinates from here on: widths below are flow units, like the SVG's.
    ctx.translate(tr[0], tr[1]);
    ctx.scale(tr[2], tr[2]);
    ctx.lineCap = "butt";
    ctx.lineJoin = "round";
    for (const wire of this.wires.values()) {
      const level = wire.level;
      if (level <= 0 || wire.spec.suppressed) continue;
      // Off the viewport, or clear of the region being repainted: nothing to stroke.
      if (!wireTouches(wire, tr, area)) continue;
      const color = wire.spec.color;
      const width = BASE_STROKE_WIDTH + level * MAX_EXTRA_STROKE_WIDTH;
      if (level >= GLOW_MIN_LEVEL) {
        // Stacked faint strokes imitate a gaussian halo without banding.
        const blur = level * MAX_GLOW_BLUR;
        const alpha = level * MAX_GLOW_OPACITY;
        ctx.strokeStyle = hexToRgba(color, alpha * HALO_LAYER_ALPHA);
        for (let k = 0; k < this.haloLayers; k++) {
          ctx.lineWidth = width + 2 * blur * (1 - k / this.haloLayers);
          ctx.stroke(wire.path);
        }
      }
      ctx.lineWidth = width;
      ctx.strokeStyle = color;
      ctx.stroke(wire.path);
    }
    if (region !== null) ctx.restore();
  }

  /**
   * Screen area covering changed wires' old and new paint.
   * "full" when over half the canvas.
   */
  private changedRegion(tr: [number, number, number]): Box | "none" | "full" {
    const canvas = this.canvas;
    if (canvas === null) return "full";
    const dpr = this.dpr;
    const view: Box = { x0: 0, y0: 0, x1: canvas.width / dpr, y1: canvas.height / dpr };
    const z = tr[2];
    const reach = MAX_PAINT_REACH * z;
    let x0 = Infinity;
    let y0 = Infinity;
    let x1 = -Infinity;
    let y1 = -Infinity;
    for (const wire of this.changed) {
      if (wire.spec.suppressed || !wireTouches(wire, tr, view)) continue;
      const b = wire.bounds;
      x0 = Math.min(x0, b.x0 * z + tr[0] - reach);
      y0 = Math.min(y0, b.y0 * z + tr[1] - reach);
      x1 = Math.max(x1, b.x1 * z + tr[0] + reach);
      y1 = Math.max(y1, b.y1 * z + tr[1] + reach);
    }
    if (x0 > x1) return "none";
    // Snap to device pixels, avoiding soft edges.
    const region: Box = {
      x0: Math.max(view.x0, Math.floor(x0 * dpr) / dpr),
      y0: Math.max(view.y0, Math.floor(y0 * dpr) / dpr),
      x1: Math.min(view.x1, Math.ceil(x1 * dpr) / dpr),
      y1: Math.min(view.y1, Math.ceil(y1 * dpr) / dpr),
    };
    const share = ((region.x1 - region.x0) * (region.y1 - region.y0)) / (view.x1 * view.y1);
    return share > PARTIAL_MAX_AREA_SHARE ? "full" : region;
  }

  stats(): unknown {
    const levels = Array.from(this.wires.values(), (w) => w.level);
    return { frames: this.frames, wires: this.wires.size, active: levels.filter((l) => l > 0).length, dpr: this.dpr, levels };
  }
}
