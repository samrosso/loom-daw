/**
 * Every node visualizer's canvas. Backing store follows pixel ratio
 * times zoom. Hairlines stay one device pixel.
 *
 * `draw` reruns on `deps`, resize, hover and settled zoom.
 * Moving parts and hover labels stay on the live overlay.
 */
import { forwardRef, useCallback, useEffect, useImperativeHandle, useLayoutEffect, useRef, type CanvasHTMLAttributes } from "react";
import type { VizBox } from "@/lib/viz/vizDraw";
import { subscribeVizRescale } from "@/lib/viz/vizRescale";

export interface VizDrawArgs {
  ctx: CanvasRenderingContext2D;
  box: VizBox;
  hover: boolean;
}

/** Backing scale cap. Bigger bitmaps get costly. */
const MAX_SCALE = 4;

/**
 * CPU backed on purpose. Large GPU canvases become composited layers.
 * About 25 cost 50 to 70 ms per frame.
 * CPU canvases cost 1 ms: measured on 91 nodes.
 * They redraw only on data or zoom changes.
 */
const CONTEXT_OPTIONS: CanvasRenderingContext2DSettings = { willReadFrequently: true };

type Props = Omit<CanvasHTMLAttributes<HTMLCanvasElement>, "height"> & {
  /**
   * Drawing height in CSS px. Omit to fill a positioned parent.
   * Absolute layout stops the bitmap size resizing the parent.
   */
  height?: number;
  draw: (args: VizDrawArgs) => void;
  /** Values the drawing depends on; a change redraws. */
  deps: ReadonlyArray<unknown>;
  /** False without hover labels, so hover skips redraws. */
  hoverLabels?: boolean;
  /** For labels a live slot paints. Here they would sit under data. */
  onHoverChange?: (hover: boolean) => void;
};

export const VizCanvas = forwardRef<HTMLCanvasElement, Props>(function VizCanvas(
  { height, draw, deps, hoverLabels = true, onHoverChange, className, style, ...rest },
  ref
) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  useImperativeHandle(ref, () => canvasRef.current as HTMLCanvasElement);
  const drawRef = useRef(draw);
  drawRef.current = draw;
  const hoverRef = useRef(false);
  const hoverChangeRef = useRef(onHoverChange);
  hoverChangeRef.current = onHoverChange;

  const measure = useCallback((): (() => void) | null => {
    const canvas = canvasRef.current;
    if (canvas === null) return null;
    const w = canvas.clientWidth;
    const h = canvas.clientHeight;
    if (w <= 0 || h <= 0) return null;
    // offsetWidth ignores canvas zoom. The bounding rect has it.
    const zoom = canvas.offsetWidth > 0 ? canvas.getBoundingClientRect().width / canvas.offsetWidth : 1;
    const scale = Math.min(MAX_SCALE, (window.devicePixelRatio || 1) * (zoom > 0 ? zoom : 1));
    const bw = Math.max(1, Math.round(w * scale));
    const bh = Math.max(1, Math.round(h * scale));
    return () => {
      if (canvas.width !== bw) canvas.width = bw;
      if (canvas.height !== bh) canvas.height = bh;
      const ctx = canvas.getContext("2d", CONTEXT_OPTIONS);
      if (ctx === null) return;
      ctx.setTransform(1, 0, 0, 1, 0, 0);
      ctx.clearRect(0, 0, bw, bh);
      ctx.setTransform(bw / w, 0, 0, bh / h, 0, 0);
      drawRef.current({ ctx, box: { x: 0, y: 0, w, h }, hover: hoverRef.current });
    };
  }, []);

  const paint = useCallback(() => {
    measure()?.();
  }, [measure]);

  // eslint-disable-next-line react-hooks/exhaustive-deps
  useLayoutEffect(paint, deps);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (canvas === null) return;
    const ro = new ResizeObserver(() => paint());
    ro.observe(canvas);
    const unsub = subscribeVizRescale(measure);
    const enter = () => {
      hoverRef.current = true;
      hoverChangeRef.current?.(true);
      if (hoverLabels) paint();
    };
    const leave = () => {
      hoverRef.current = false;
      hoverChangeRef.current?.(false);
      if (hoverLabels) paint();
    };
    canvas.addEventListener("pointerenter", enter);
    canvas.addEventListener("pointerleave", leave);
    void document.fonts?.ready.then(paint);
    return () => {
      ro.disconnect();
      unsub();
      canvas.removeEventListener("pointerenter", enter);
      canvas.removeEventListener("pointerleave", leave);
    };
  }, [paint, measure, hoverLabels]);

  return (
    <canvas
      ref={canvasRef}
      className={`viz-canvas node-box__visualizer${height === undefined ? " viz-canvas--fill" : ""}${className ? ` ${className}` : ""}`}
      // +2: the 1px border on each side, box-sizing is border-box.
      style={height === undefined ? style : { height: height + 2, ...style }}
      {...rest}
    />
  );
});
