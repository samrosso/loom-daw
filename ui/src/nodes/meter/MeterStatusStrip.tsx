/**
 * One thin row under the Meter's tabs, on every view except Level (which
 * already shows all of it): L/R peak bars, short-term loudness, the max peak
 * since the last reset and the clip count. So a Spectrum or Scope reading
 * never hides that the signal is clipping.
 *
 * Reads the node's session (meter/meterSession.ts), which steps the same
 * ballistics, max latch and clip baseline the Level view shows, so the
 * numbers here and there always agree. Labels are DOM; the bars and digits
 * are painted on the live overlay.
 */
import { useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, tokenColor } from "@/live/overlay/slotStyle";
import { meterColor, METER_CEILING_DB, METER_FLOOR_DB } from "@/nodes/meterShared";
import type { MeterSession } from "@/nodes/meter/meterSession";

function formatLufs(value: number): string {
  return value <= -99 ? "−∞" : value.toFixed(1);
}

export function MeterStatusStrip({ nodeId, session }: { nodeId: number; session: MeterSession }) {
  const leftRef = useRef<HTMLDivElement>(null);
  const rightRef = useRef<HTMLDivElement>(null);
  const shortRef = useRef<HTMLSpanElement>(null);
  const maxRef = useRef<HTMLSpanElement>(null);
  const clipRef = useRef<HTMLSpanElement>(null);

  useLiveSlot({
    kind: "meter.status",
    sources: [{ channel: "meterNodeState", key: nodeId }],
    parts: () => [leftRef.current, rightRef.current, shortRef.current, maxRef.current, clipRef.current],
    draw(ctx, [left, right, short, max, clip]) {
      const c = session.level.cur;
      const pct = (db: number) =>
        Math.min(1, Math.max(0, (db - METER_FLOOR_DB) / (METER_CEILING_DB - METER_FLOOR_DB)));
      const bar = (part: typeof left, db: number) => {
        if (part.w <= 0) return;
        ctx.fillStyle = meterColor(db);
        ctx.fillRect(part.x, part.y, part.w * pct(db), part.h);
      };
      bar(left, c.peakLeftDb);
      bar(right, c.peakRightDb);
      drawTextIn(ctx, short, formatLufs(liveStore.get("meterNodeState", nodeId)?.lufsShortTerm ?? -100));
      const maxDb = session.level.maxPeakDb;
      drawTextIn(ctx, max, Number.isFinite(maxDb) ? maxDb.toFixed(1) : "−∞");
      const clips = session.level.text[7] ?? "0";
      drawTextIn(ctx, clip, clips, clips === "0" ? undefined : tokenColor("red-400"));
    },
    debug: () => session.level.text[7] ?? "0",
  });

  return (
    <div className="meter-status">
      <div className="meter-status__bars" aria-hidden="true">
        <div ref={leftRef} className="meter-status__bar" />
        <div ref={rightRef} className="meter-status__bar" />
      </div>
      <span className="meter-status__label">S</span>
      <span ref={shortRef} className="meter-status__value" />
      <span className="meter-status__label">Max</span>
      <span ref={maxRef} className="meter-status__value" />
      <span className="meter-status__label">Clip</span>
      <span ref={clipRef} className="meter-status__value meter-status__value--count" />
    </div>
  );
}
