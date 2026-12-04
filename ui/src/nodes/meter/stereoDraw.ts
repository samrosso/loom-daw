/**
 * Stereo drawing shared by the Stereo Utility node and the Meter's Stereo
 * view: a goniometer region beside or above two level bars, Correlation
 * (-1..+1, tick at 0) and Width (side over mid amplitude, 0..200%, tick at
 * 100%). Moved out of StereoUtilityNode.tsx unchanged, plus the column
 * layout the taller Meter uses.
 */
import { devicePx, vizLabel, vizVLine, type VizBox } from "@/lib/viz/vizDraw";
import { vizColor, vizEdgeColor, vizPalette } from "@/lib/viz/vizStyle";
import { formatPercent } from "@/lib/format";

const BAR_H = 6;
const BAR_PAD_X = 8;
// vizBars' fill alpha: a level bar, not an area under a curve.
const BAR_FILL_ALPHA = 0.5;
// The Width bar's full scale, as side over mid amplitude.
const WIDTH_MAX = 2;

export interface Regions {
  gonio: VizBox;
  corr: VizBox;
  width: VizBox;
}

// The goniometer takes a square on the left, the two bars share the rest,
// at a third and two thirds of the height.
export function regions(box: VizBox): Regions {
  const side = Math.min(box.h, box.w / 2);
  const x0 = box.x + side + BAR_PAD_X;
  const w = Math.max(0, box.x + box.w - BAR_PAD_X - x0);
  const bar = (at: number): VizBox => ({ x: x0, y: Math.round(box.y + box.h * at - BAR_H / 2), w, h: BAR_H });
  return { gonio: { x: box.x, y: box.y, w: side, h: box.h }, corr: bar(1 / 3), width: bar(2 / 3) };
}

// DESIGN NOTE: StereoAnalyzer's width is side energy over mid energy. The bar
// shows its square root, side over mid amplitude: for a balanced,
// uncorrelated input that reads exactly the Width knob (0 at mono, 100% at
// the input's own width, 200% at the top), so turning the knob moves the bar
// one to one. The Meter's Correlation view prints the raw energy ratio.
export function sideOverMid(widthEnergyRatio: number): number {
  return Math.sqrt(Math.max(0, widthEnergyRatio));
}

export function corrX(bar: VizBox, correlation: number): number {
  return bar.x + ((Math.max(-1, Math.min(1, correlation)) + 1) / 2) * bar.w;
}

export function widthX(bar: VizBox, ratio: number): number {
  return bar.x + (Math.min(WIDTH_MAX, ratio) / WIDTH_MAX) * bar.w;
}

// The reference ticks: Correlation 0, Width 100%. Painted by the slot too,
// after the fills, since the overlay covers the canvas.
export function barTicks(ctx: CanvasRenderingContext2D, r: Regions): void {
  const tick = (bar: VizBox, x: number) => vizVLine(ctx, { ...bar, y: bar.y - 2, h: bar.h + 4 }, x, vizPalette().zero);
  tick(r.corr, corrX(r.corr, 0));
  tick(r.width, widthX(r.width, 1));
}

// A solid level span with the lighter top edge.
export function barFill(ctx: CanvasRenderingContext2D, bar: VizBox, xa: number, xb: number): void {
  const x = Math.min(xa, xb);
  const w = Math.abs(xb - xa);
  if (w <= 0) return;
  ctx.fillStyle = vizColor("audio", BAR_FILL_ALPHA);
  ctx.fillRect(x, bar.y, w, bar.h);
  ctx.fillStyle = vizEdgeColor("audio");
  ctx.fillRect(x, bar.y, w, devicePx(ctx));
}

export function barLabels(ctx: CanvasRenderingContext2D, r: Regions, values?: { correlation: number; ratio: number }): void {
  const above = (bar: VizBox) => bar.y - 3;
  vizLabel(ctx, "Corr", r.corr.x, above(r.corr), "left", "bottom");
  vizLabel(ctx, "Width", r.width.x, above(r.width), "left", "bottom");
  if (values === undefined) return;
  const right = r.corr.x + r.corr.w;
  vizLabel(ctx, values.correlation.toFixed(2), right, above(r.corr), "right", "bottom");
  vizLabel(ctx, formatPercent(values.ratio), right, above(r.width), "right", "bottom");
}

// The Meter's layout: the goniometer as a square on top, centered, the two
// bars stacked under it across the full width. Falls back to the row layout
// when the box is wider than tall enough for a useful square.
// Room for two bars, each with its name and value on a line above it.
const COLUMN_BARS_H = 60;
export function columnRegions(box: VizBox): Regions {
  if (box.w >= 2 * box.h) return regions(box);
  const side = Math.max(0, Math.min(box.w, box.h - COLUMN_BARS_H));
  const gonio = { x: box.x + (box.w - side) / 2, y: box.y, w: side, h: side };
  const top = box.y + side;
  const span = box.y + box.h - top;
  const bar = (at: number): VizBox => ({
    x: box.x + BAR_PAD_X,
    y: Math.round(top + span * at - BAR_H / 2),
    w: Math.max(0, box.w - 2 * BAR_PAD_X),
    h: BAR_H,
  });
  return { gonio, corr: bar(0.38), width: bar(0.85) };
}
