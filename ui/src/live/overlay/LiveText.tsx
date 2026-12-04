/**
 * Tick-rate text painted on the live overlay.
 * The span is empty. `widthEm` must fit the longest string.
 */
import { useRef } from "react";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn } from "@/live/overlay/slotStyle";
import type { LiveSource } from "@/live/useLive";

export function LiveText({
  className,
  kind,
  sources,
  text,
  widthEm,
  flexible = false,
}: {
  className: string;
  kind: string;
  sources: readonly LiveSource[];
  /** The string to show, from the live store. Called on every draw. */
  text: () => string;
  widthEm: number;
  /** Class already sizes the width: do not set one. */
  flexible?: boolean;
}) {
  const ref = useRef<HTMLSpanElement>(null);
  const last = useRef("");
  useLiveSlot({
    kind,
    sources,
    parts: () => [ref.current],
    draw(ctx, [part]) {
      last.current = text();
      drawTextIn(ctx, part, last.current);
    },
    debug: () => last.current,
  });
  return (
    <span
      ref={ref}
      className={className}
      style={{ display: "inline-block", height: "1lh", ...(flexible ? {} : { width: `${widthEm}em` }) }}
    />
  );
}
