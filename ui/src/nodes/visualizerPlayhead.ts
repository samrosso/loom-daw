/**
 * Playhead for LFO, Envelope, Curve and Sampler visualizers.
 * An overlay slot over a static canvas.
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
      // Negative playback position hides the line.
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
