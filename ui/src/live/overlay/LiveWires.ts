/**
 * LiveWires: the level glow of every wire, painted on one canvas that sits
 * UNDER the node layer.
 *
 * A wire used to change its stroke width and a `drop-shadow` filter at the
 * live level, which meant a DOM write, a render surface and a blur pass per
 * wire per tick (step 2 measured it: with every node visual static, hiding the
 * wires alone took the playing graph from 17 to 60 fps). The wire's SVG paths
 * now stay static (the base stroke, the hit-test path, selection and the
 * splice/pending-delete previews are all unchanged DOM); this canvas paints
 * the level-dependent extra thickness and halo beneath them. The static path
 * is drawn on top in the same color, so the two read as one wire that swells.
 *
 * Wires go through nodes' own z-order for free: this canvas is below React
 * Flow's renderer (which holds the edges and the nodes), so a node covers a
 * wire's glow exactly as it covers the wire.
 *
 * Framework-free, like LiveOverlay.
 */
import { liveStore } from "@/live/liveStore";
import { BEAT_WIRES, cancelBeat, markBeatDrew, requestBeat } from "@/live/frameBeat";
import type { FlowStoreLike } from "@/live/overlay/LiveOverlay";

const BASE_STROKE_WIDTH = 2;
const MAX_EXTRA_STROKE_WIDTH = 4;
const MAX_GLOW_BLUR = 6;
const MAX_GLOW_OPACITY = 0.5;
// 16 steps: one step is a quarter of a flow unit of stroke width, below what the
// eye follows on a moving level, and half as many level changes trigger a redraw
// as at 32.
const LEVEL_QUANTIZE_STEPS = 16;
const GLOW_MIN_LEVEL = 0.12;
// Each halo layer is a full stroke of the wire's path, and the GPU pays for the
// path every time, so the halo is two layers: 6 cost 1.6s of GPU per 5s on the
// 98 node graph, 3 cost 0.5s and still read as a smooth glow. Two was tried (with
// the per-layer alpha raised to match) and showed distinct bands on a zoomed wire.
const HALO_LAYERS = 3;
const HALO_LAYER_ALPHA = 0.25;
// The farthest a wire's paint reaches from its centerline, in flow units: half the
// widest halo stroke, plus one for antialiasing.
const MAX_PAINT_REACH = (BASE_STROKE_WIDTH + MAX_EXTRA_STROKE_WIDTH + 2 * MAX_GLOW_BLUR) / 2 + 1;
// A partial redraw that would clear more than this share of the canvas is a full one.
const PARTIAL_MAX_AREA_SHARE = 0.5;

/**
 * Device-pixel cap for the wire canvas. Infinity means the real devicePixelRatio.
 * Left alone on purpose: a lower cap while the view is still would resize the
 * canvas (a reallocation, and a clear) every time a pan or zoom starts or stops.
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
  /** True while the splice or pending-delete preview owns the wire's look. */
  suppressed: boolean;
}

/** An axis-aligned box. Flow units for a wire's bounds, CSS pixels for a screen region. */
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
  /** The path's control-point box in flow units, cached with the path. */
  bounds: Box;
  raw: number;
  level: number;
  unsub: () => void;
}

const UNBOUNDED: Box = { x0: -Infinity, y0: -Infinity, x1: Infinity, y1: Infinity };

/**
 * The box of a path's endpoints and control points. A bezier stays inside the hull
 * of its control points, so this bounds the curve without flattening it. A path
 * that is not plain absolute M/C/L/Z data is unbounded: always drawn, never culled.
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

/** True when the wire's paint, padded for the widest stroke and halo, meets `r` (screen px). */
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
  // True when only a full redraw is right: first paint, resize, a wire added,
  // removed or restyled.
  private dirty = true;
  // Wires whose quantized level moved since the last draw and nothing else did,
  // so a still view can repaint just their area.
  private changed = new Set<Wire>();
  private dprCap = WIRES_DPR_CAP;
  private cssW = 0;
  private cssH = 0;
  private dpr = 1;
  private lastTransform: [number, number, number] = [NaN, NaN, NaN];
  private frames = 0;
  // Tunable at runtime from the debug API, for the perf experiments.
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
      // A wire whose quantized level did not move paints nothing new.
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

    // A still view with only level changes repaints just the area those wires cover.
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
      // Clip as well as clear, so the redraw of the wires that cross the region
      // cannot paint outside it and double up what is already there.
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
        // drop-shadow(0 0 blur color): a halo that fades out over `blur` px. A stack
        // of widening, faint strokes stands in for the gaussian, so the falloff
        // reads as a gradient and not as bands.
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
   * The screen area (CSS px, snapped outward to whole device pixels) the changed
   * wires' old and new paint can cover. "none" when every changed wire is off the
   * viewport, "full" when the area is more than half the canvas.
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
    // Snap outward to device pixels, so the clip and the clear have no soft edge.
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
