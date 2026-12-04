/**
 * A shape preview (oscillator wave, LFO, envelope, curve LFO): one curve,
 * built as an SVG path string in a `viewW` x `viewH` space, drawn solid
 * into a VizCanvas. `fill` closes the area to the zero line ("mid") or the
 * floor ("bottom"). Hover shows the value scale.
 */
import { forwardRef } from "react";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { fitPath, vizCornerLabel, vizShape, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, type VizSignal } from "@/lib/viz/vizStyle";

interface Props {
  /** The curve, an open SVG path from x=0 to x=viewW. */
  d: string;
  viewW: number;
  viewH: number;
  /** View-space margin above and below a full-scale value. */
  margin: number;
  signal: VizSignal;
  fill: "mid" | "bottom";
  className?: string;
}

export const VizCurvePreview = forwardRef<HTMLCanvasElement, Props>(function VizCurvePreview(
  { d, viewW, viewH, margin, signal, fill, className },
  ref
) {
  return (
    <VizCanvas
      ref={ref}
      height={VIZ_HEIGHT.preview}
      className={className}
      deps={[d, viewW, viewH, margin, signal, fill]}
      draw={({ ctx, box, hover }) => {
        const baseView = fill === "mid" ? viewH / 2 : viewH - margin;
        const baseY = box.y + (baseView / viewH) * box.h;
        vizZeroLine(ctx, box, baseY);
        if (!d) return;
        const area = `${d} L${viewW},${baseView} L0,${baseView} Z`;
        vizShape(ctx, signal, { line: fitPath(d, viewW, viewH, box), area: fitPath(area, viewW, viewH, box) });
        if (!hover) return;
        if (fill === "mid") {
          vizCornerLabel(ctx, box, "+1", "tl");
          vizCornerLabel(ctx, box, "-1", "bl");
        } else {
          vizCornerLabel(ctx, box, "1", "tl");
          vizCornerLabel(ctx, box, "0", "bl");
        }
      }}
    />
  );
});
