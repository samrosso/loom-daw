/**
 * Log Hz by dB plot geometry, in viewBox units.
 * Filter and Parametric EQ draw their curves on it.
 */
import { clamp } from "@/lib/math";
import { devicePx, freqAtFraction, freqFraction, vizFreqLabels, vizLabel, VIZ_FREQ_MAX, VIZ_FREQ_MIN, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_MARGIN as MARGIN } from "@/lib/viz/vizStyle";

// +-24 dB, the backend Gain clamp.
export const DB_RANGE = 24;

export function dbPlot(width: number, height: number) {
  const dbToY = (db: number): number => {
    const t = (clamp(db, -DB_RANGE, DB_RANGE) + DB_RANGE) / (2 * DB_RANGE);
    return height - MARGIN - t * (height - 2 * MARGIN);
  };
  const boxY = (box: VizBox, db: number): number => box.y + (dbToY(db) / height) * box.h;

  return {
    hzToX: (hz: number): number => freqFraction(clamp(hz, VIZ_FREQ_MIN, VIZ_FREQ_MAX)) * width,
    xToHz: (x: number): number => freqAtFraction(clamp(x / width, 0, 1)),
    dbToY,
    yToDb: (y: number): number => ((height - MARGIN - y) / (height - 2 * MARGIN)) * 2 * DB_RANGE - DB_RANGE,

    // Spectrum bars of 0..1, each an equal slice of width.
    fillBands(ctx: CanvasRenderingContext2D, box: VizBox, bands: number[] | undefined): void {
      if (!bands || bands.length === 0) return;
      const bandW = box.w / bands.length;
      const gap = devicePx(ctx);
      const sy = box.h / height;
      const usableH = (height - 2 * MARGIN) * sy;
      const baseY = box.y + (height - MARGIN) * sy;
      for (let i = 0; i < bands.length; i++) {
        const barH = clamp(bands[i], 0, 1) * usableH;
        if (barH > 0) ctx.fillRect(box.x + i * bandW, baseY - barH, Math.max(gap, bandW - gap), barH);
      }
    },

    // dB labels left, clear of frequency labels.
    labels(ctx: CanvasRenderingContext2D, box: VizBox): void {
      vizFreqLabels(ctx, box);
      vizLabel(ctx, "+12", box.x + 3, boxY(box, 12) - 2, "left", "bottom");
      vizLabel(ctx, "0 dB", box.x + 3, boxY(box, 0) - 2, "left", "bottom");
      vizLabel(ctx, "-12", box.x + 3, boxY(box, -12) - 2, "left", "bottom");
    },

    boxY,
  };
}
