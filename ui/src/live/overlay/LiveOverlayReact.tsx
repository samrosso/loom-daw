/**
 * React bindings for LiveOverlay.
 *
 *   <LiveOverlayProvider name="canvas">   above <ReactFlow>, so every node sees it
 *     <ReactFlow> ... <LiveOverlayCanvas /> </ReactFlow>   the canvas, inside
 *
 * A node component then calls `useLiveSlot(spec)` (see LiveOverlay.ts for the
 * spec) with refs to its placeholder elements. Outside a provider (an editor
 * panel) the hook reports `active: false`, and a component that is also used
 * there keeps its DOM write path for that case.
 */
import { createContext, useCallback, useContext, useLayoutEffect, useMemo, useRef, type ReactNode } from "react";
import { useStoreApi } from "@xyflow/react";
import { LiveOverlay, type FlowStoreLike, type LiveSlotHandle, type LiveSlotSpec } from "@/live/overlay/LiveOverlay";
import { LiveWires, type WireSpec } from "@/live/overlay/LiveWires";
import { perfFlags } from "@/live/overlay/slotStyle";
import { useGraphStore } from "@/store";

/** One overlay (node visuals, above the nodes) and one wire layer (under them) per React Flow instance. */
interface LiveOverlayHost {
  overlay: LiveOverlay;
  wires: LiveWires;
}

const LiveOverlayContext = createContext<LiveOverlayHost | null>(null);

/** Every mounted host, for the debug API. */
const hosts = new Set<LiveOverlayHost>();

declare global {
  interface Window {
    __loomLiveOverlay?: {
      stats(): unknown[];
      wireStats(): unknown[];
      /** Caps the node overlay's device pixel ratio; 0 removes the cap. */
      setDprCap(cap: number): void;
      /** Same, for the wire layer. */
      setWireDprCap(cap: number): void;
      /** Runtime switches for perf experiments. */
      tune(opts: { clipUncovered?: boolean; haloLayers?: number; steps?: number; skip?: string[]; noText?: boolean; noRoundClip?: boolean; panAnimation?: boolean; movePartial?: boolean; stillZoom?: number }): void;
    };
  }
}

function installDebugApi(): void {
  window.__loomLiveOverlay ??= {
    stats: () => Array.from(hosts, (h) => h.overlay.stats()),
    wireStats: () => Array.from(hosts, (h) => h.wires.stats()),
    setDprCap: (cap) => {
      for (const h of hosts) h.overlay.setDprCap(cap);
    },
    setWireDprCap: (cap) => {
      for (const h of hosts) h.wires.setDprCap(cap);
    },
    tune: (opts) => {
      if (opts.noText !== undefined) perfFlags.noText = opts.noText;
      if (opts.noRoundClip !== undefined) perfFlags.noRoundClip = opts.noRoundClip;
      if (opts.panAnimation !== undefined) perfFlags.panAnimation = opts.panAnimation;
      if (opts.movePartial !== undefined) perfFlags.movePartial = opts.movePartial;
      for (const h of hosts) {
        h.overlay.tune({ clipUncovered: opts.clipUncovered, skip: opts.skip, stillZoom: opts.stillZoom });
        h.wires.tune({ haloLayers: opts.haloLayers, steps: opts.steps });
      }
    },
  };
}

export function LiveOverlayProvider({ name, children }: { name: string; children: ReactNode }) {
  const host = useMemo<LiveOverlayHost>(() => ({ overlay: new LiveOverlay(name), wires: new LiveWires() }), [name]);
  useLayoutEffect(() => {
    hosts.add(host);
    installDebugApi();
    return () => {
      hosts.delete(host);
      host.overlay.dispose();
      host.wires.dispose();
    };
  }, [host]);
  const stillWhenZoomedOut = useGraphStore((s) => s.stillWhenZoomedOut);
  useLayoutEffect(() => {
    host.overlay.setStillWhenZoomedOut(stillWhenZoomedOut);
  }, [host, stillWhenZoomedOut]);
  return <LiveOverlayContext.Provider value={host}>{children}</LiveOverlayContext.Provider>;
}

/**
 * The overlay's canvas. Render it as a child of <ReactFlow> so it sits above
 * the node layer (the renderer is z-index 4; this is a later sibling at the
 * same level) and below React Flow's panels (z-index 5).
 */
export function LiveOverlayCanvas() {
  const overlay = useContext(LiveOverlayContext)?.overlay ?? null;
  const flow = useStoreApi() as unknown as FlowStoreLike;
  const ref = useRef<HTMLCanvasElement>(null);
  useLayoutEffect(() => {
    const canvas = ref.current;
    if (overlay === null || canvas === null) return undefined;
    overlay.attach(canvas, flow);
    return () => overlay.detach();
  }, [overlay, flow]);
  return <canvas ref={ref} className="live-overlay" />;
}

/**
 * Registers a slot for the component's lifetime. `spec` may be a fresh object
 * every render: only the content of `sources` decides what is subscribed, and
 * the latest `parts`/`draw`/`onData` closures are always the ones called.
 * `active` is false outside an overlay. `enabled` false registers nothing (a knob
 * with no modulation source) but keeps the hook order.
 */
export function useLiveSlot(spec: LiveSlotSpec, enabled = true): { active: boolean; invalidate: () => void; remeasure: () => void } {
  const overlay = useContext(LiveOverlayContext)?.overlay ?? null;
  const specRef = useRef(spec);
  specRef.current = spec;
  const handleRef = useRef<LiveSlotHandle | null>(null);

  const sourcesKey = spec.sources.map((s) => `${s.channel}:${s.key ?? ""}`).join("|");
  useLayoutEffect(() => {
    if (overlay === null || !enabled) return undefined;
    const fixed: LiveSlotSpec = {
      kind: specRef.current.kind,
      sources: specRef.current.sources,
      bleed: specRef.current.bleed,
      parts: () => specRef.current.parts(),
      draw: (ctx, parts) => specRef.current.draw(ctx, parts),
      onData: () => specRef.current.onData?.(),
      shouldDraw: specRef.current.shouldDraw === undefined ? undefined : () => specRef.current.shouldDraw?.() ?? true,
      debug: () => specRef.current.debug?.(),
    };
    const handle = overlay.register(fixed);
    handleRef.current = handle;
    return () => {
      handle.dispose();
      handleRef.current = null;
    };
    // `sources` content is what `sourcesKey` stands for; the closures are read through the ref.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [overlay, sourcesKey, spec.kind, enabled]);

  const invalidate = useCallback(() => handleRef.current?.invalidate(), []);
  const remeasure = useCallback(() => handleRef.current?.remeasure(), []);
  return { active: overlay !== null, invalidate, remeasure };
}

/**
 * The wire layer's canvas, a child of <ReactFlow> like LiveOverlayCanvas but
 * BELOW the renderer (z-index 1), so nodes cover a wire's glow as they cover
 * the wire.
 */
export function LiveWiresCanvas() {
  const wires = useContext(LiveOverlayContext)?.wires ?? null;
  const flow = useStoreApi() as unknown as FlowStoreLike;
  const ref = useRef<HTMLCanvasElement>(null);
  useLayoutEffect(() => {
    const canvas = ref.current;
    if (wires === null || canvas === null) return undefined;
    wires.attach(canvas, flow);
    return () => wires.detach();
  }, [wires, flow]);
  return <canvas ref={ref} className="live-wires" />;
}

/** Registers one wire's level glow with the wire layer for the component's lifetime. */
export function useLiveWire(spec: WireSpec): void {
  const wires = useContext(LiveOverlayContext)?.wires ?? null;
  const handleRef = useRef<ReturnType<LiveWires["register"]> | null>(null);
  // Registered once per edge; every later render of the wire (it moved, its color or
  // the intensity changed) goes through update().
  useLayoutEffect(() => {
    if (wires === null) return undefined;
    const handle = wires.register(spec);
    handleRef.current = handle;
    return () => {
      handle.dispose();
      handleRef.current = null;
    };
    // `spec` is re-sent by the effect below; only the edge identity re-registers.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [wires, spec.edgeId]);
  useLayoutEffect(() => {
    handleRef.current?.update(spec);
  }, [spec.d, spec.color, spec.intensity, spec.suppressed]);
}

/**
 * A ref callback for an in-node popup that is not portaled out of its node (a
 * dropdown list, an inline menu). While the element is mounted the overlay
 * will not paint over it. A no-op outside a graph canvas. Pass it as the
 * popup's `ref`.
 */
export function useOccluderRef(): (el: HTMLElement | null) => void {
  const overlay = useContext(LiveOverlayContext)?.overlay ?? null;
  const remove = useRef<(() => void) | null>(null);
  return useCallback(
    (el: HTMLElement | null) => {
      remove.current?.();
      remove.current = el !== null && overlay !== null ? overlay.addOccluder(el) : null;
    },
    [overlay]
  );
}
