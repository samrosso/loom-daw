/**
 * The Meter's Stereo view: the goniometer on top, Correlation and Width bars
 * under it. Replaces the separate Correlation and Gonio views, and draws
 * with the Stereo Utility node's own code (meter/stereoDraw.ts), so the two
 * read the same way.
 *
 * Correlation and width are pushed on every tick whatever the view
 * (StereoAnalyzer runs them always); the goniometer points only while this
 * view is active. The eight-frame goniometer trail lives here, the
 * correlation hold in the node's session, which keeps stepping while this
 * view is hidden. Bar names and values are always drawn; only the
 * goniometer's axis letters wait for hover, like every visualizer's scale.
 */
import { useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizPalette } from "@/lib/viz/vizStyle";
import { useLazyRef } from "@/nodes/meterShared";
import { drawGonioGrid, drawGonioTrail, gonioLabels, pushGonioFrame, type GonioFrame } from "@/nodes/meter/gonioDraw";
import { barFill, barLabels, barTicks, columnRegions, corrX, sideOverMid, widthX } from "@/nodes/meter/stereoDraw";
import type { MeterSession } from "@/nodes/meter/meterSession";

export function StereoView({ nodeId, session }: { nodeId: number; session: MeterSession }) {
  const hasReading = useLiveSelector("meterNodeState", nodeId, (m) => m !== undefined);
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hovered = useRef(false);
  const s = useLazyRef(() => ({ history: [] as GonioFrame[], lastX: null as number[] | null }));

  const { active, invalidate, remeasure } = useLiveSlot({
    kind: "meter.stereo",
    sources: [{ channel: "meterNodeState", key: nodeId }],
    parts: () => [canvasRef.current],
    // Every tick's frame goes into the trail even when frames drop.
    onData() {
      const m = liveStore.get("meterNodeState", nodeId);
      const x = m?.gonioX;
      const y = m?.gonioY;
      if (x === undefined || y === undefined || x.length === 0 || x === s.lastX) return;
      s.lastX = x;
      pushGonioFrame(s.history, { x, y });
    },
    draw(ctx, [part]) {
      const box = insideBorder(part);
      const m = liveStore.get("meterNodeState", nodeId);
      if (box.w <= 0 || box.h <= 0 || m === undefined) return;
      const r = columnRegions(box);

      // A loud or wide signal reaches past the plot; keep it off the bars.
      ctx.save();
      ctx.beginPath();
      ctx.rect(r.gonio.x, r.gonio.y, r.gonio.w, r.gonio.h);
      ctx.clip();
      drawGonioTrail(ctx, r.gonio, s.history);
      ctx.restore();

      const ratio = sideOverMid(m.width);
      barFill(ctx, r.corr, corrX(r.corr, 0), corrX(r.corr, m.correlation));
      barFill(ctx, r.width, r.width.x, widthX(r.width, ratio));
      barTicks(ctx, r);
      // The lowest recent correlation, held by the session. A neutral marker.
      const hx = corrX(r.corr, session.correlationHeld);
      ctx.fillStyle = vizPalette().marker;
      ctx.fillRect(Math.max(r.corr.x, Math.min(hx - 1, r.corr.x + r.corr.w - 2)), r.corr.y - 1, 2, r.corr.h + 2);

      barLabels(ctx, r, { correlation: m.correlation, ratio });
      if (hovered.current) gonioLabels(ctx, r.gonio);
    },
    debug: () => liveStore.get("meterNodeState", nodeId)?.correlation ?? 0,
  });
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [hasReading, remeasure, invalidate]);

  return (
    <div className="meter-view">
      <div className="meter-view__plot">
        <VizCanvas
          ref={canvasRef}
          deps={[active]}
          hoverLabels={!active}
          onHoverChange={(over) => {
            hovered.current = over;
            invalidate();
          }}
          draw={({ ctx, box, hover }) => {
            const r = columnRegions(box);
            drawGonioGrid(ctx, r.gonio);
            ctx.fillStyle = vizPalette().grid;
            ctx.fillRect(r.corr.x, r.corr.y, r.corr.w, r.corr.h);
            ctx.fillRect(r.width.x, r.width.y, r.width.w, r.width.h);
            barTicks(ctx, r);
            // The bar names stay visible without the overlay too.
            if (!active) barLabels(ctx, r);
            if (hover && !active) gonioLabels(ctx, r.gonio);
          }}
        />
      </div>
    </div>
  );
}
