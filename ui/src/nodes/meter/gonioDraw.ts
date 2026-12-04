/**
 * Goniometer drawing shared with the Stereo Utility node.
 * Points arrive pre-rotated 45 degrees: mono is vertical.
 * Callers keep the fading trail via pushGonioFrame.
 */
import { screenPx, vizHLine, vizLabel, vizVLine, type VizBox } from "@/lib/viz/vizDraw";
import { vizColor, vizPalette } from "@/lib/viz/vizStyle";

export const GONIO_FRAME_HISTORY = 8;
const VIS_SIZE = 100;
// Rotated points reach radius 1.0. This leaves headroom.
const SCALE = VIS_SIZE * 0.35;

export type GonioFrame = { x: readonly number[]; y: readonly number[] };

/** Appends a frame, dropping the oldest past the limit. */
export function pushGonioFrame(history: GonioFrame[], frame: GonioFrame): void {
  history.push(frame);
  if (history.length > GONIO_FRAME_HISTORY) history.shift();
}

/** Half the L/R diagonals' length: a full-scale hard-panned signal's reach, plus a margin. */
function diagonalReach(box: VizBox): number {
  return (Math.min(box.w, box.h) / VIS_SIZE) * SCALE * 1.2;
}

/** Static grid: Mid vertical, Side horizontal, L/R diagonals. */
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

/** Hover labels for M, S, L and R axes. */
export function gonioLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  const cx = box.x + box.w / 2;
  const cy = box.y + box.h / 2;
  const r = diagonalReach(box);
  vizLabel(ctx, "M", cx + 3, box.y + 2);
  vizLabel(ctx, "L", cx - r, cy - r, "right", "bottom");
  vizLabel(ctx, "R", cx + r, cy - r, "left", "bottom");
  vizLabel(ctx, "S", box.x + box.w - 3, cy - 2, "right", "bottom");
}
