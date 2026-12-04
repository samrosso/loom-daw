/**
 * Goniometer drawing shared by the Meter node's Goniometer view and the
 * Stereo Utility node. Points come from StereoAnalyzer
 * (Source/Nodes/Analysis/StereoAnalyzer.h), already rotated 45 degrees so a
 * mono signal draws a vertical line. The backend publishes one block's
 * points per tick; the fading trail of the last FRAME_HISTORY frames is
 * kept by the caller (pushGonioFrame).
 */
import { screenPx, vizHLine, vizLabel, vizVLine, type VizBox } from "@/lib/viz/vizDraw";
import { vizColor, vizPalette } from "@/lib/viz/vizStyle";

export const GONIO_FRAME_HISTORY = 8;
const VIS_SIZE = 100;
// L/R in [-1, 1] rotated by 1/sqrt(2) gives a combined radius up to ~1.0 for
// in-phase/anti-phase content - this leaves headroom inside the plot
// without needing a hard clamp on the points themselves.
const SCALE = VIS_SIZE * 0.35;

export type GonioFrame = { x: readonly number[]; y: readonly number[] };

/** Appends a frame to the trail, dropping the oldest past GONIO_FRAME_HISTORY. */
export function pushGonioFrame(history: GonioFrame[], frame: GonioFrame): void {
  history.push(frame);
  if (history.length > GONIO_FRAME_HISTORY) history.shift();
}

/** Half the L/R diagonals' length: a full-scale hard-panned signal's reach, plus a margin. */
function diagonalReach(box: VizBox): number {
  return (Math.min(box.w, box.h) / VIS_SIZE) * SCALE * 1.2;
}

/** Mid (mono) vertical, Side horizontal, L and R on the diagonals. Static, under the trail. */
export function drawGonioGrid(ctx: CanvasRenderingContext2D, box: VizBox): void {
  const cx = box.x + box.w / 2;
  const cy = box.y + box.h / 2;
  const r = diagonalReach(box);
  vizVLine(ctx, box, cx, vizPalette().zero);
  vizHLine(ctx, box, cy);
  ctx.save();
  ctx.strokeStyle = vizPalette().grid;
  ctx.lineWidth = screenPx(ctx);
  ctx.beginPath();
  ctx.moveTo(cx - r, cy - r);
  ctx.lineTo(cx + r, cy + r);
  ctx.moveTo(cx + r, cy - r);
  ctx.lineTo(cx - r, cy + r);
  ctx.stroke();
  ctx.restore();
}

/** The trail, newest frame opaque, older frames fading. A square plot centered in `box`. */
export function drawGonioTrail(ctx: CanvasRenderingContext2D, box: VizBox, history: readonly GonioFrame[]): void {
  if (history.length === 0) return;
  const k = Math.min(box.w, box.h) / VIS_SIZE;
  ctx.save();
  ctx.translate(box.x + box.w / 2, box.y + box.h / 2);
  ctx.scale(k, k);
  ctx.strokeStyle = vizColor("audio");
  ctx.lineWidth = screenPx(ctx);
  ctx.lineJoin = "round";
  history.forEach((frame, i) => {
    ctx.globalAlpha = ((i + 1) / history.length) * 0.9;
    ctx.beginPath();
    frame.x.forEach((v, j) => {
      const y = -(frame.y[j] ?? 0) * SCALE;
      if (j === 0) ctx.moveTo(v * SCALE, y);
      else ctx.lineTo(v * SCALE, y);
    });
    ctx.stroke();
  });
  ctx.restore();
}

/** Hover labels: M on the vertical, L and R on the diagonals, S on the horizontal. */
export function gonioLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  const cx = box.x + box.w / 2;
  const cy = box.y + box.h / 2;
  const r = diagonalReach(box);
  vizLabel(ctx, "M", cx + 3, box.y + 2);
  vizLabel(ctx, "L", cx - r, cy - r, "right", "bottom");
  vizLabel(ctx, "R", cx + r, cy - r, "left", "bottom");
  vizLabel(ctx, "S", box.x + box.w - 3, cy - 2, "right", "bottom");
}
