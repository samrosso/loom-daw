/**
 * The frame every node visualizer draws into: a bordered canvas whose backing
 * store follows devicePixelRatio times the canvas zoom, so hairlines stay one
 * device pixel and waveform columns stay one pixel wide at any zoom.
 *
 * `draw` gets the content box in layout px and whether the pointer is over the
 * visualizer (scale labels show only then). It runs again when `deps` change,
 * on resize, on hover, and after a zoom settles (vizRescale.ts). Moving parts
 * (playheads, scope traces) stay on the live overlay, which measures this
 * canvas like any other part; their slot also paints the hover labels.
 */
import { forwardRef, useCallback, useEffect, useImperativeHandle, useLayoutEffect, useRef, type CanvasHTMLAttributes } from "react";
import type { VizBox } from "@/lib/viz/vizDraw";
import { subscribeVizRescale } from "@/lib/viz/vizRescale";

export interface VizDrawArgs {
  ctx: CanvasRenderingContext2D;
  box: VizBox;
  hover: boolean;
}

/** Backing-store scale cap: zoom 2 on a 2x screen, beyond that the bitmap gets costly. */
const MAX_SCALE = 4;

/**
 * CPU-backed on purpose. Once the zoom makes a backing store big enough,
 * Chromium moves a 2D canvas to the GPU, and a GPU canvas is its own
 * composited layer. With about 25 of them in a project, every frame's
 * layerize had to sort the whole page's paint chunks around them: 50 to
 * 70 ms a frame at zoom 1 while playing (10 fps), against 1 ms with CPU
 * canvases (measured on a 91-node project). These canvases only redraw
 * on a data or zoom change, so the CPU raster costs nothing per frame.
 */
const CONTEXT_OPTIONS: CanvasRenderingContext2DSettings = { willReadFrequently: true };

type Props = Omit<CanvasHTMLAttributes<HTMLCanvasElement>, "height"> & {
  /**
   * Drawing height in CSS px (VIZ_HEIGHT). Omit to fill the parent, which
   * must then be positioned: the canvas is laid out absolutely so its
   * backing-store size never feeds back into the parent's height.
   */
  height?: number;
  draw: (args: VizDrawArgs) => void;
  /** Values the drawing depends on; a change redraws. */
  deps: ReadonlyArray<unknown>;
  /** False for a visualizer with no hover labels, so hover does not redraw it. */
  hoverLabels?: boolean;
  /**
   * Hover, for labels a live slot paints over its data: the overlay sits
   * above this canvas, so a label drawn here would sit under the data.
   */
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

  const paint = useCallback(() => {
    const canvas = canvasRef.current;
    if (canvas === null) return;
    const w = canvas.clientWidth;
    const h = canvas.clientHeight;
    if (w <= 0 || h <= 0) return;
    // offsetWidth is layout px, the bounding rect is after the canvas zoom.
    const zoom = canvas.offsetWidth > 0 ? canvas.getBoundingClientRect().width / canvas.offsetWidth : 1;
    const scale = Math.min(MAX_SCALE, (window.devicePixelRatio || 1) * (zoom > 0 ? zoom : 1));
    const bw = Math.max(1, Math.round(w * scale));
    const bh = Math.max(1, Math.round(h * scale));
    if (canvas.width !== bw) canvas.width = bw;
    if (canvas.height !== bh) canvas.height = bh;
    const ctx = canvas.getContext("2d", CONTEXT_OPTIONS);
    if (ctx === null) return;
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.clearRect(0, 0, bw, bh);
    ctx.setTransform(bw / w, 0, 0, bh / h, 0, 0);
    drawRef.current({ ctx, box: { x: 0, y: 0, w, h }, hover: hoverRef.current });
  }, []);

  // eslint-disable-next-line react-hooks/exhaustive-deps
  useLayoutEffect(paint, deps);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (canvas === null) return;
    const ro = new ResizeObserver(() => paint());
    ro.observe(canvas);
    const unsub = subscribeVizRescale(paint);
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
  }, [paint, hoverLabels]);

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
