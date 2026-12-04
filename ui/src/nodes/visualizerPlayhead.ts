/**
 * The moving playhead of an LFO, Envelope, Custom Curve or Sampler node's visualizer.
 * The curve stays a static VizCanvas; the playhead is a live overlay slot drawn
 * over the canvas's content box (inside its 1px border), as a neutral marker.
 */
import { useRef, type RefObject } from "react";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { liveStore } from "@/live/liveStore";
import { vizMarker } from "@/lib/viz/vizDraw";

export function useVisualizerPlayhead(
  elRef: RefObject<Element | null>,
  channel: "lfoPhases" | "envelopePhases" | "curveLfoPhases" | "samplerPlayback",
  nodeId: number
): void {
  const last = useRef(0);
  useLiveSlot({
    kind: `playhead.${channel}`,
    sources: [{ channel, key: nodeId }],
    parts: () => [elRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      // A phase channel always draws (no value reads as 0); a playback channel
      // reports a negative position while nothing plays, which hides the line.
      const raw = liveStore.get(channel, nodeId) ?? (channel === "samplerPlayback" ? -1 : 0);
      if (raw < 0) {
        last.current = -1;
        return;
      }
      last.current = Math.min(1, raw);
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();
      vizMarker(ctx, box, box.x + last.current * box.w, { width: 1.5 });
    },
    debug: () => last.current,
  });
}
