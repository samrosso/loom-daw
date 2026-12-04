/**
 * LiveOverlay: one canvas per React Flow instance that draws every tick-rate
 * visual inside the graph's nodes, so the DOM under the nodes stays still
 * during playback.
 *
 * Why: with ticks costing zero React renders (step 1b), the remaining playback
 * cost was the browser re-rasterizing every node tile that contained a moving
 * bar, digit or playhead. A static DOM is cheap; a changing DOM is not (see
 * the removed spec 2026-10-31-ui-perf-step2-live-overlay-design (git history) for
 * the measurements). A node keeps its static markup (tracks, labels, ticks)
 * and registers a SLOT: the moving parts are painted here instead.
 *
 * A slot is a set of placeholder elements (its "parts") inside one node, plus a
 * draw function. The overlay measures each part once relative to its node,
 * then per frame places the node from React Flow's own store (position, z,
 * size, viewport transform) and calls `draw` in NODE-LOCAL layout pixels, i.e.
 * the same coordinates the DOM was laid out in, so a draw function never sees
 * the zoom or the device pixel ratio.
 *
 * Occlusion: the canvas sits above every node, so a slot must not paint where
 * a higher node covers it. Each part is clipped to its rect minus the rects of
 * all nodes above its own (React Flow's z order), as a union of disjoint rects.
 *
 * Framework-free like liveStore: the React bindings are in LiveOverlayReact.tsx.
 */
import { liveStore, type LiveChannel } from "@/live/liveStore";
import { BEAT_OVERLAY, cancelBeat, markBeatDrew, requestBeat } from "@/live/frameBeat";
import { perfFlags } from "@/live/overlay/slotStyle";

/** A part's box in node-local layout pixels (what the DOM laid out, unzoomed). */
export interface PartRect {
  x: number;
  y: number;
  w: number;
  h: number;
  /** The placeholder element, for reading computed text style once. */
  el: Element | null;
}

export interface LiveSlotSpec {
  /** Category label for the debug API, e.g. "meter.gauge". */
  kind: string;
  /** Live keys whose change marks the slot dirty. A key of undefined watches nothing. */
  sources: ReadonlyArray<{ channel: LiveChannel; key: string | number | undefined }>;
  /** The placeholder elements to draw into. Evaluated at measure time; a null part has an empty rect. */
  parts(): ReadonlyArray<Element | null>;
  /**
   * Paints the slot. `ctx` is already positioned at the node's top-left, scaled
   * to layout pixels and clipped to the parts' visible area. Reads liveStore
   * itself and keeps ballistics and hold state in its own closure.
   */
  draw(ctx: CanvasRenderingContext2D, parts: readonly PartRect[]): void;
  /**
   * Layout pixels the slot may paint outside its parts' boxes (a glow, a ring).
   * Widens each part's clip, and with it the occlusion test. Default 0.
   */
  bleed?: number;
  /** Runs synchronously on every change of a source, for state that must see every tick. */
  onData?(): void;
  /**
   * Asked on every change of a source, after onData: false means this change
   * would not alter what the slot draws, so the slot is not marked dirty. For a
   * readout that changes a few times a second while its source ticks at 30Hz.
   */
  shouldDraw?(): boolean;
  /** The last value this slot drew, for the debug API. */
  debug?(): unknown;
}

export interface LiveSlotHandle {
  /** Draw this slot again on the next frame (a prop it depends on changed). */
  invalidate(): void;
  /** Measure the parts again (the component's structure changed). */
  remeasure(): void;
  dispose(): void;
}

/** The slice of React Flow's store the overlay reads. Structurally typed to keep this file free of RF imports. */
export interface FlowStoreLike {
  getState(): {
    transform: [number, number, number];
    nodeLookup: ReadonlyMap<
      string,
      {
        hidden?: boolean;
        width?: number;
        height?: number;
        measured: { width?: number; height?: number };
        internals: { positionAbsolute: { x: number; y: number }; z: number };
      }
    >;
  };
  subscribe(listener: () => void): () => void;
}

interface Rect {
  x: number;
  y: number;
  w: number;
  h: number;
}

interface Slot {
  id: number;
  spec: LiveSlotSpec;
  nodeEl: Element | null;
  nodeId: string | null;
  rects: PartRect[];
  observed: Element[];
  needsMeasure: boolean;
  dirty: boolean;
  unsubs: Array<() => void>;
  draws: number;
  dataEvents: number;
  visible: boolean;
}

interface NodeBox {
  x: number;
  y: number;
  w: number;
  h: number;
  rank: number;
}

/** Device-pixel cap for the backing store. Infinity means the real devicePixelRatio. */
export const OVERLAY_DPR_CAP = Infinity;

const NODE_SELECTOR = ".react-flow__node";

/** Above this many nodes moved in one frame, a full frame is cheaper than the damage bookkeeping. */
const MAX_MOVED_PARTIAL = 8;

/**
 * Below this canvas zoom the overlay draws nothing: node text is under 4px
 * tall there and the moving parts are a few pixels wide. On a 91-node
 * project at its fit view (zoom 0.16, playing) the overlay cost about 40%
 * of the main thread's time and 75% of the GPU process's. A user choice
 * (2026-11-30): off, not throttled. The static node markup stays.
 * Settings > Visual can turn this off (stillWhenZoomedOut), via setStillWhenZoomedOut.
 */
export const STILL_BELOW_ZOOM = 0.35;

function intersects(a: Rect, b: Rect): boolean {
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

/** `r` minus the union of `covers`, as disjoint rects. Pieces abut exactly, so a union clip shows no seam. */
export function subtractRects(r: Rect, covers: readonly Rect[]): Rect[] {
  let pieces: Rect[] = [r];
  for (const c of covers) {
    const next: Rect[] = [];
    for (const p of pieces) {
      if (!intersects(p, c)) {
        next.push(p);
        continue;
      }
      const pb = p.y + p.h;
      const pr = p.x + p.w;
      const cb = c.y + c.h;
      const cr = c.x + c.w;
      if (c.y > p.y) next.push({ x: p.x, y: p.y, w: p.w, h: c.y - p.y });
      if (cb < pb) next.push({ x: p.x, y: cb, w: p.w, h: pb - cb });
      const y0 = Math.max(p.y, c.y);
      const y1 = Math.min(pb, cb);
      if (c.x > p.x) next.push({ x: p.x, y: y0, w: c.x - p.x, h: y1 - y0 });
      if (cr < pr) next.push({ x: cr, y: y0, w: pr - cr, h: y1 - y0 });
    }
    pieces = next;
    if (pieces.length === 0) break;
  }
  return pieces;
}

let nextSlotId = 1;

export class LiveOverlay {
  readonly name: string;
  private canvas: HTMLCanvasElement | null = null;
  private ctx: CanvasRenderingContext2D | null = null;
  private flow: FlowStoreLike | null = null;
  private unsubFlow: (() => void) | null = null;
  private canvasObserver: ResizeObserver | null = null;
  private partObserver: ResizeObserver | null = null;
  // Element -> slots that measure it, so one observer serves every slot.
  private observedBy = new Map<Element, Set<Slot>>();
  private slots = new Set<Slot>();
  // Elements (open in-node menus) that cover everything, nodes included.
  private occluders = new Set<Element>();
  // True while a frameBeat request for this overlay is pending.
  private queued = false;
  private needFull = true;
  private dprCap = OVERLAY_DPR_CAP;
  // Clip every slot to its parts even when nothing covers it (off by default: the
  // draw functions stay inside their own boxes). Tunable for the perf experiments.
  private clipUncovered = false;
  private cssW = 0;
  private cssH = 0;
  private dpr = 1;

  // Geometry cache of the last pass, so a frame can tell whether anything that
  // affects placement or occlusion moved. Flat: x, y, w, h, z per node.
  private geom = new Float64Array(0);
  private geomCount = 0;
  private lastTransform: [number, number, number] = [NaN, NaN, NaN];
  // Nodes whose box or z changed in the last readGeometry, when that was the
  // only change (same viewport, same node count). Null for any other change.
  private movedIds: string[] | null = null;
  private boxes = new Map<string, NodeBox>();
  private ranked: Array<{ id: string } & Rect> = [];
  // Occluder rects of the last pass, in canvas CSS pixels (see readOccluders).
  private occRects: Rect[] = [];

  private frames = 0;
  private fullFrames = 0;
  private partialFrames = 0;

  constructor(name: string) {
    this.name = name;
  }

  // -- Attach / detach -------------------------------------------------------

  attach(canvas: HTMLCanvasElement, flow: FlowStoreLike): void {
    this.detach();
    this.canvas = canvas;
    this.flow = flow;
    this.ctx = canvas.getContext("2d");
    this.unsubFlow = flow.subscribe(() => this.schedule());
    this.canvasObserver = new ResizeObserver(() => {
      this.resizeCanvas();
      // Resizing clears the bitmap, so redraw before this frame paints.
      this.needFull = true;
      this.drawNow();
    });
    this.canvasObserver.observe(canvas);
    this.resizeCanvas();
    this.needFull = true;
    this.schedule();
  }

  detach(): void {
    this.unschedule();
    this.unsubFlow?.();
    this.unsubFlow = null;
    this.canvasObserver?.disconnect();
    this.canvasObserver = null;
    this.canvas = null;
    this.ctx = null;
    this.flow = null;
  }

  dispose(): void {
    this.detach();
    for (const slot of Array.from(this.slots)) this.unregister(slot);
    this.partObserver?.disconnect();
    this.partObserver = null;
  }

  // Slot kind prefixes that are not drawn (experiments only).
  private skipKinds: string[] = [];

  private stillZoom = STILL_BELOW_ZOOM;
  // True once the canvas was cleared for a zoomed-out view.
  private stillCleared = false;

  /** Settings > Visual's switch: false keeps drawing at every zoom. */
  setStillWhenZoomedOut(on: boolean): void {
    const next = on ? STILL_BELOW_ZOOM : 0;
    if (next === this.stillZoom) return;
    this.stillZoom = next;
    this.needFull = true;
    this.drawNow();
  }

  tune(opts: { clipUncovered?: boolean; skip?: string[]; stillZoom?: number }): void {
    if (opts.clipUncovered !== undefined) this.clipUncovered = opts.clipUncovered;
    if (opts.skip !== undefined) this.skipKinds = opts.skip;
    if (opts.stillZoom !== undefined) this.stillZoom = opts.stillZoom;
    this.needFull = true;
    this.drawNow();
  }

  /** Overrides the device-pixel cap at runtime (the perf harness compares caps). */
  setDprCap(cap: number): void {
    this.dprCap = cap > 0 ? cap : Infinity;
    this.resizeCanvas();
    this.needFull = true;
    this.drawNow();
  }

  private resizeCanvas(): void {
    const canvas = this.canvas;
    if (canvas === null) return;
    const cssW = canvas.clientWidth;
    const cssH = canvas.clientHeight;
    const dpr = Math.min(window.devicePixelRatio || 1, this.dprCap);
    const w = Math.max(1, Math.round(cssW * dpr));
    const h = Math.max(1, Math.round(cssH * dpr));
    this.cssW = cssW;
    this.cssH = cssH;
    this.dpr = dpr;
    if (canvas.width !== w) canvas.width = w;
    if (canvas.height !== h) canvas.height = h;
  }

  // -- Occluders -------------------------------------------------------------

  /**
   * An element that must not be painted over while it exists: an in-node popup
   * (a dropdown) that is not portaled out of the node. It counts as above every
   * node. Returns the remover.
   */
  addOccluder(el: Element): () => void {
    this.occluders.add(el);
    this.needFull = true;
    this.schedule();
    return () => {
      this.occluders.delete(el);
      this.needFull = true;
      this.schedule();
    };
  }

  // -- Slots -----------------------------------------------------------------

  register(spec: LiveSlotSpec): LiveSlotHandle {
    const slot: Slot = {
      id: nextSlotId++,
      spec,
      nodeEl: null,
      nodeId: null,
      rects: [],
      observed: [],
      needsMeasure: true,
      dirty: true,
      unsubs: [],
      draws: 0,
      dataEvents: 0,
      visible: false,
    };
    this.slots.add(slot);
    const onChange = () => {
      slot.dataEvents++;
      spec.onData?.();
      if (spec.shouldDraw !== undefined && !spec.shouldDraw()) return;
      slot.dirty = true;
      this.schedule();
    };
    spec.onData?.();
    for (const s of spec.sources) {
      if (s.key === undefined) continue;
      slot.unsubs.push(liveStore.subscribe(s.channel, s.key as never, onChange));
    }
    this.observeParts(slot);
    this.schedule();
    return {
      invalidate: () => {
        slot.dirty = true;
        this.schedule();
      },
      remeasure: () => {
        slot.needsMeasure = true;
        this.observeParts(slot);
        this.schedule();
      },
      dispose: () => this.unregister(slot),
    };
  }

  private unregister(slot: Slot): void {
    if (!this.slots.delete(slot)) return;
    for (const u of slot.unsubs) u();
    slot.unsubs.length = 0;
    this.unobserve(slot);
    // The slot's pixels have to go: repaint everything.
    this.needFull = true;
    this.schedule();
  }

  // Watches each part and the node box, so a resize or reflow re-measures the slot.
  private observeParts(slot: Slot): void {
    if (this.partObserver === null) {
      this.partObserver = new ResizeObserver((entries) => {
        let any = false;
        for (const entry of entries) {
          const set = this.observedBy.get(entry.target);
          if (set === undefined) continue;
          for (const s of set) {
            s.needsMeasure = true;
            any = true;
          }
        }
        // Before paint: a freshly mounted slot shows its first frame immediately.
        if (any) this.drawNow();
      });
    }
    this.unobserve(slot);
    const parts = slot.spec.parts();
    const watch: Element[] = [];
    for (const p of parts) if (p !== null) watch.push(p);
    const nodeEl = watch.length > 0 ? (watch[0].closest(NODE_SELECTOR) ?? null) : null;
    slot.nodeEl = nodeEl;
    slot.nodeId = nodeEl?.getAttribute("data-id") ?? null;
    if (nodeEl !== null) watch.push(nodeEl);
    for (const el of watch) {
      let set = this.observedBy.get(el);
      if (set === undefined) {
        set = new Set();
        this.observedBy.set(el, set);
        this.partObserver.observe(el);
      }
      set.add(slot);
    }
    slot.observed = watch;
  }

  private unobserve(slot: Slot): void {
    for (const el of slot.observed) {
      const set = this.observedBy.get(el);
      if (set === undefined) continue;
      set.delete(slot);
      if (set.size === 0) {
        this.observedBy.delete(el);
        this.partObserver?.unobserve(el);
      }
    }
    slot.observed = [];
  }

  // -- Frame loop ------------------------------------------------------------

  private schedule(): void {
    if (this.queued || this.canvas === null) return;
    this.queued = true;
    requestBeat(BEAT_OVERLAY, this.onBeat);
  }

  private unschedule(): void {
    if (!this.queued) return;
    this.queued = false;
    cancelBeat(BEAT_OVERLAY, this.onBeat);
  }

  private onBeat = (): void => {
    this.queued = false;
    this.drawNow();
  };

  private measure(slots: Slot[], zoom: number): void {
    // Reads only, so the layout is flushed at most once.
    const nodeRects = new Map<Element, DOMRect>();
    for (const slot of slots) {
      const parts = slot.spec.parts();
      // A part list that changed shape (a conditional part) re-resolves the node.
      const first = parts.find((p) => p !== null) ?? null;
      const nodeEl = first?.closest(NODE_SELECTOR) ?? null;
      if (nodeEl !== slot.nodeEl) this.observeParts(slot);
      if (nodeEl === null) {
        slot.rects = parts.map(() => ({ x: 0, y: 0, w: 0, h: 0, el: null }));
        slot.needsMeasure = false;
        continue;
      }
      let nr = nodeRects.get(nodeEl);
      if (nr === undefined) {
        nr = nodeEl.getBoundingClientRect();
        nodeRects.set(nodeEl, nr);
      }
      slot.rects = parts.map((el) => {
        if (el === null) return { x: 0, y: 0, w: 0, h: 0, el: null };
        const r = el.getBoundingClientRect();
        return { x: (r.left - nr.left) / zoom, y: (r.top - nr.top) / zoom, w: r.width / zoom, h: r.height / zoom, el };
      });
      slot.needsMeasure = false;
    }
  }

  /**
   * Reads the viewport and every node's placement from React Flow's store.
   * Returns true when anything that affects where or whether a slot paints
   * changed since the last pass.
   */
  private readGeometry(): boolean {
    const flow = this.flow;
    if (flow === null) return false;
    const st = flow.getState();
    const tr = st.transform;
    let structural = tr[0] !== this.lastTransform[0] || tr[1] !== this.lastTransform[1] || tr[2] !== this.lastTransform[2];
    this.lastTransform = [tr[0], tr[1], tr[2]];

    const lookup = st.nodeLookup;
    const need = lookup.size * 5;
    if (this.geom.length < need) {
      this.geom = new Float64Array(need * 2);
      structural = true;
    }
    if (lookup.size !== this.geomCount) structural = true;
    this.geomCount = lookup.size;

    const geom = this.geom;
    const moved: string[] = [];
    let i = 0;
    for (const [id, node] of lookup) {
      const p = node.internals.positionAbsolute;
      const w = node.measured.width ?? node.width ?? 0;
      const h = node.measured.height ?? node.height ?? 0;
      const z = node.hidden ? -1e9 : node.internals.z;
      if (geom[i] !== p.x || geom[i + 1] !== p.y || geom[i + 2] !== w || geom[i + 3] !== h || geom[i + 4] !== z) {
        geom[i] = p.x;
        geom[i + 1] = p.y;
        geom[i + 2] = w;
        geom[i + 3] = h;
        geom[i + 4] = z;
        moved.push(id);
      }
      i += 5;
    }
    this.movedIds = structural ? null : moved;
    return structural || moved.length > 0;
  }

  /**
   * Reads every occluder's rect (relative to the canvas, snapped to device
   * pixels) into occRects. Returns true when the set or any rect changed since
   * the last read, which makes the frame a full one so stale pixels clear.
   */
  private readOccluders(): boolean {
    const next: Rect[] = [];
    if (this.occluders.size > 0 && this.canvas !== null) {
      const dpr = this.dpr;
      const snap = (v: number) => Math.round(v * dpr) / dpr;
      const origin = this.canvas.getBoundingClientRect();
      for (const el of this.occluders) {
        const r = el.getBoundingClientRect();
        const x0 = snap(r.left - origin.left);
        const y0 = snap(r.top - origin.top);
        next.push({ x: x0, y: y0, w: snap(r.right - origin.left) - x0, h: snap(r.bottom - origin.top) - y0 });
      }
    }
    const prev = this.occRects;
    this.occRects = next;
    if (prev.length !== next.length) return true;
    for (let i = 0; i < next.length; i++) {
      const a = prev[i];
      const b = next[i];
      if (a.x !== b.x || a.y !== b.y || a.w !== b.w || a.h !== b.h) return true;
    }
    return false;
  }

  /** Node boxes in screen CSS pixels, snapped to device pixels, plus the bottom-to-top order. */
  private buildBoxes(): void {
    const flow = this.flow;
    if (flow === null) return;
    const st = flow.getState();
    const [tx, ty, zoom] = st.transform;
    const dpr = this.dpr;
    const snap = (v: number) => Math.round(v * dpr) / dpr;
    const list: Array<{ id: string; z: number; order: number } & Rect> = [];
    let order = 0;
    for (const [id, node] of st.nodeLookup) {
      order++;
      if (node.hidden) continue;
      const p = node.internals.positionAbsolute;
      const w = (node.measured.width ?? node.width ?? 0) * zoom;
      const h = (node.measured.height ?? node.height ?? 0) * zoom;
      if (w <= 0 || h <= 0) continue;
      const x0 = snap(tx + p.x * zoom);
      const y0 = snap(ty + p.y * zoom);
      list.push({ id, z: node.internals.z, order, x: x0, y: y0, w: snap(tx + p.x * zoom + w) - x0, h: snap(ty + p.y * zoom + h) - y0 });
    }
    // Same z: the later node paints above, as in the DOM.
    list.sort((a, b) => a.z - b.z || a.order - b.order);
    // Open menus sit above every node. Their rects were read from the DOM by
    // readOccluders (they are not nodes), so a partial frame reuses these boxes
    // and a moved or resized menu forces a full frame instead.
    for (const r of this.occRects) list.push({ id: "", z: Infinity, order: ++order, x: r.x, y: r.y, w: r.w, h: r.h });
    this.boxes.clear();
    this.ranked = list;
    list.forEach((n, rank) => this.boxes.set(n.id, { x: n.x, y: n.y, w: n.w, h: n.h, rank }));
  }

  private drawNow(): void {
    const ctx = this.ctx;
    const canvas = this.canvas;
    if (ctx === null || canvas === null || this.flow === null) return;
    this.unschedule();
    if (this.cssW <= 0 || this.cssH <= 0) {
      this.resizeCanvas();
      if (this.cssW <= 0 || this.cssH <= 0) return;
    }

    const geometryChanged = this.readGeometry();
    const zoom = this.lastTransform[2];

    if (zoom < this.stillZoom) {
      if (!this.stillCleared) {
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        ctx.clearRect(0, 0, canvas.width, canvas.height);
        this.stillCleared = true;
      }
      for (const slot of this.slots) {
        slot.dirty = false;
        slot.visible = false;
      }
      // Zooming back in repaints everything.
      this.needFull = true;
      return;
    }
    this.stillCleared = false;

    const stale: Slot[] = [];
    for (const slot of this.slots) if (slot.needsMeasure) stale.push(slot);
    if (stale.length > 0) this.measure(stale, zoom);

    // Open menus no longer force a full frame: their rects are cached with the
    // boxes, and only a change to the set or a rect does.
    const occludersChanged = this.readOccluders();
    const moved = this.movedIds;
    // A node drag moves one node (or a few) and nothing else: repaint only
    // where they were and where they are, not all 90 nodes' slots.
    const moveOnly =
      perfFlags.movePartial &&
      geometryChanged &&
      moved !== null &&
      moved.length <= MAX_MOVED_PARTIAL &&
      !this.needFull &&
      stale.length === 0 &&
      !occludersChanged;
    const full = this.needFull || (geometryChanged && !moveOnly) || stale.length > 0 || occludersChanged;
    const bounds: Rect = { x: 0, y: 0, w: this.cssW, h: this.cssH };
    const damage = moveOnly && moved !== null ? this.moveDamage(moved, zoom, bounds) : [];
    let anyDirty = false;
    if (!full) {
      for (const slot of this.slots) {
        if (!slot.dirty) continue;
        // A dirty slot fully outside the viewport neither draws nor clears. Its
        // pixels are not on the canvas, and panning back in is a full frame.
        if (!this.slotNearViewport(slot, bounds, zoom)) {
          slot.dirty = false;
          slot.visible = false;
          continue;
        }
        anyDirty = true;
      }
      if (!anyDirty && damage.length === 0) return;
    }

    if (full) this.buildBoxes();
    this.frames++;
    markBeatDrew();
    const dpr = this.dpr;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    if (full) {
      ctx.clearRect(0, 0, this.cssW, this.cssH);
      this.fullFrames++;
      this.needFull = false;
    } else {
      this.partialFrames++;
    }

    const [tx, ty] = this.lastTransform;
    for (const slot of this.slots) {
      if (!full && !slot.dirty) continue;
      slot.dirty = false;
      this.drawSlot(ctx, slot, tx, ty, zoom, bounds, !full);
    }

    if (damage.length > 0) {
      // Clear the damage and repaint every slot that reaches into it, clipped
      // to it: outside the clip the old pixels are still right, and a
      // translucent slot painted twice there would build up.
      ctx.save();
      ctx.beginPath();
      for (const r of damage) ctx.rect(r.x, r.y, r.w, r.h);
      ctx.clip();
      for (const r of damage) ctx.clearRect(r.x, r.y, r.w, r.h);
      for (const slot of this.slots) {
        if (slot.nodeId === null) continue;
        const box = this.boxes.get(slot.nodeId);
        if (box === undefined) continue;
        const pad = (slot.spec.bleed ?? 0) * zoom;
        const reach: Rect = { x: box.x - pad, y: box.y - pad, w: box.w + 2 * pad, h: box.h + 2 * pad };
        if (damage.some((r) => intersects(reach, r))) this.drawSlot(ctx, slot, tx, ty, zoom, bounds, false);
      }
      ctx.restore();
    }
  }

  /**
   * The screen rects a move-only frame must repaint: everything each moved
   * node and its slots covered before the move and cover after it, snapped
   * outward to device pixels so the clear and the clip share exact edges.
   * Rebuilds the node boxes, so call it before anything reads them.
   */
  private moveDamage(moved: readonly string[], zoom: number, bounds: Rect): Rect[] {
    // Each moved node's slot extent, in layout px from the node's origin: a
    // part (plus its bleed) may reach past the node's own box.
    const extent = new Map<string, { x0: number; y0: number; x1: number; y1: number }>();
    for (const id of moved) extent.set(id, { x0: 0, y0: 0, x1: 0, y1: 0 });
    for (const slot of this.slots) {
      const e = slot.nodeId === null ? undefined : extent.get(slot.nodeId);
      if (e === undefined) continue;
      const b = slot.spec.bleed ?? 0;
      for (const p of slot.rects) {
        if (p.w <= 0 || p.h <= 0) continue;
        e.x0 = Math.min(e.x0, p.x - b);
        e.y0 = Math.min(e.y0, p.y - b);
        e.x1 = Math.max(e.x1, p.x + p.w + b);
        e.y1 = Math.max(e.y1, p.y + p.h + b);
      }
    }
    const dpr = this.dpr;
    const out: Rect[] = [];
    // One CSS px of slack covers the box origin's device-pixel snapping.
    const add = (id: string) => {
      const box = this.boxes.get(id);
      const e = extent.get(id);
      if (box === undefined || e === undefined) return;
      const x0 = Math.floor((Math.min(box.x, box.x + e.x0 * zoom) - 1) * dpr) / dpr;
      const y0 = Math.floor((Math.min(box.y, box.y + e.y0 * zoom) - 1) * dpr) / dpr;
      const x1 = Math.ceil((Math.max(box.x + box.w, box.x + e.x1 * zoom) + 1) * dpr) / dpr;
      const y1 = Math.ceil((Math.max(box.y + box.h, box.y + e.y1 * zoom) + 1) * dpr) / dpr;
      const r = { x: x0, y: y0, w: x1 - x0, h: y1 - y0 };
      if (intersects(r, bounds)) out.push(r);
    };
    for (const id of moved) add(id);
    this.buildBoxes();
    for (const id of moved) add(id);
    return out;
  }

  /** False when the slot's node box (plus its bleed) lies fully outside the viewport, or the slot has no box. */
  private slotNearViewport(slot: Slot, bounds: Rect, zoom: number): boolean {
    if (slot.nodeId === null) return false;
    const box = this.boxes.get(slot.nodeId);
    if (box === undefined) return false;
    const pad = (slot.spec.bleed ?? 0) * zoom;
    return intersects({ x: box.x - pad, y: box.y - pad, w: box.w + 2 * pad, h: box.h + 2 * pad }, bounds);
  }

  private drawSlot(
    ctx: CanvasRenderingContext2D,
    slot: Slot,
    tx: number,
    ty: number,
    zoom: number,
    bounds: Rect,
    clearFirst: boolean
  ): void {
    slot.visible = false;
    if (slot.nodeId === null || slot.rects.length === 0) return;
    if (this.skipKinds.length > 0 && this.skipKinds.some((k) => slot.spec.kind.startsWith(k))) return;
    const box = this.boxes.get(slot.nodeId);
    const node = this.flow?.getState().nodeLookup.get(slot.nodeId);
    if (box === undefined || node === undefined) return;
    const dpr = this.dpr;
    const snap = (v: number) => Math.round(v * dpr) / dpr;
    const p = node.internals.positionAbsolute;
    const originX = tx + p.x * zoom;
    const originY = ty + p.y * zoom;

    const bleed = slot.spec.bleed ?? 0;
    const pieces: Rect[] = [];
    let covered = false;
    for (const part of slot.rects) {
      if (part.w <= 0 || part.h <= 0) continue;
      const x0 = snap(originX + (part.x - bleed) * zoom);
      const y0 = snap(originY + (part.y - bleed) * zoom);
      const r: Rect = {
        x: x0,
        y: y0,
        w: snap(originX + (part.x + part.w + bleed) * zoom) - x0,
        h: snap(originY + (part.y + part.h + bleed) * zoom) - y0,
      };
      if (r.w <= 0 || r.h <= 0 || !intersects(r, bounds)) continue;
      // Nodes above this one, bottom to top order: ranks after ours.
      const covers: Rect[] = [];
      for (let k = box.rank + 1; k < this.ranked.length; k++) {
        const c = this.ranked[k];
        if (intersects(r, c)) covers.push(c);
      }
      if (covers.length === 0) pieces.push(r);
      else {
        covered = true;
        for (const piece of subtractRects(r, covers)) if (piece.w > 0 && piece.h > 0) pieces.push(piece);
      }
    }
    if (pieces.length === 0) return;
    slot.visible = true;

    ctx.save();
    let minX = Infinity;
    let minY = Infinity;
    let maxX = -Infinity;
    let maxY = -Infinity;
    for (const r of pieces) {
      if (r.x < minX) minX = r.x;
      if (r.y < minY) minY = r.y;
      if (r.x + r.w > maxX) maxX = r.x + r.w;
      if (r.y + r.h > maxY) maxY = r.y + r.h;
    }
    // A clip is a path op the GPU pays for on every slot of every frame, so it is
    // only set where a higher node actually covers part of the slot (or when the
    // experiment switch asks for it). Unoccluded, the slot's own draw stays inside
    // its parts, and the clear below is a plain rect.
    if (covered || this.clipUncovered) {
      ctx.beginPath();
      for (const r of pieces) ctx.rect(r.x, r.y, r.w, r.h);
      ctx.clip();
    }
    if (clearFirst) ctx.clearRect(minX, minY, maxX - minX, maxY - minY);
    ctx.translate(originX, originY);
    ctx.scale(zoom, zoom);
    try {
      slot.spec.draw(ctx, slot.rects);
      slot.draws++;
    } catch (err) {
      // One visual throwing must not blank the rest.
      console.error("live slot draw threw", slot.spec.kind, err);
    }
    ctx.restore();
  }

  // -- Debug -----------------------------------------------------------------

  stats(): unknown {
    const slots = Array.from(this.slots).map((s) => ({
      id: s.id,
      kind: s.spec.kind,
      node: s.nodeId,
      draws: s.draws,
      dataEvents: s.dataEvents,
      visible: s.visible,
      value: s.spec.debug?.(),
    }));
    const byKind: Record<string, { slots: number; draws: number; visible: number }> = {};
    for (const s of slots) {
      const k = (byKind[s.kind] ??= { slots: 0, draws: 0, visible: 0 });
      k.slots++;
      k.draws += s.draws;
      if (s.visible) k.visible++;
    }
    return {
      name: this.name,
      frames: this.frames,
      fullFrames: this.fullFrames,
      partialFrames: this.partialFrames,
      dpr: this.dpr,
      stillZoom: this.stillZoom,
      canvas: this.canvas === null ? null : { w: this.canvas.width, h: this.canvas.height },
      byKind,
      slots,
    };
  }
}
