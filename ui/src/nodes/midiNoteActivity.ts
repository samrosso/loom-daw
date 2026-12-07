/**
 * Fading note markers for MIDI Transpose and Velocity.
 * rAF runs only while markers fade.
 */
import { useEffect, useRef, type RefObject } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import type { VizBox } from "@/lib/viz/vizDraw";

export interface NoteMarker {
  inNote: number;
  inVelocity: number;
  outNote: number;
  outVelocity: number;
  /** performance.now() when the tick carrying it arrived. */
  t: number;
}

export const MARKER_FADE_MS = 1200;
// Older markers drop early.
const MAX_MARKERS = 16;

/** 1 when new, 0 at MARKER_FADE_MS. */
export function markerAlpha(marker: NoteMarker, now: number): number {
  return Math.max(0, 1 - (now - marker.t) / MARKER_FADE_MS);
}

export function useNoteActivitySlot({
  nodeId,
  kind,
  canvasRef,
  draw,
}: {
  nodeId: number;
  kind: string;
  canvasRef: RefObject<HTMLCanvasElement | null>;
  /** Paints markers, then anything above them. */
  draw: (ctx: CanvasRenderingContext2D, box: VizBox, markers: readonly NoteMarker[], now: number) => void;
}): { active: boolean; invalidate: () => void } {
  // Seeded so remounts don't replay notes.
  const state = useRef({ markers: [] as NoteMarker[], lastSeq: liveStore.get("midiNoteActivity", nodeId)?.seq ?? -1 });
  const raf = useRef<number | null>(null);

  const slot = useLiveSlot({
    kind,
    sources: [{ channel: "midiNoteActivity", key: nodeId }],
    parts: () => [canvasRef.current],
    onData() {
      const live = liveStore.get("midiNoteActivity", nodeId);
      const s = state.current;
      if (live === undefined || live.seq === s.lastSeq) return;
      s.lastSeq = live.seq;
      const now = performance.now();
      const e = live.events;
      for (let i = 0; i + 3 < e.length; i += 4) {
        s.markers.push({ inNote: e[i], inVelocity: e[i + 1], outNote: e[i + 2], outVelocity: e[i + 3], t: now });
      }
      if (s.markers.length > MAX_MARKERS) s.markers.splice(0, s.markers.length - MAX_MARKERS);
      if (e.length > 0 && raf.current === null) {
        const tick = () => {
          slot.invalidate();
          const t = performance.now();
          raf.current = s.markers.some((m) => t - m.t < MARKER_FADE_MS) ? requestAnimationFrame(tick) : null;
        };
        raf.current = requestAnimationFrame(tick);
      }
    },
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      const now = performance.now();
      const s = state.current;
      // Expired markers are dropped here.
      while (s.markers.length > 0 && now - s.markers[0].t >= MARKER_FADE_MS) s.markers.shift();
      draw(ctx, box, s.markers, now);
    },
    debug: () => state.current.lastSeq,
  });

  useEffect(
    () => () => {
      if (raf.current !== null) cancelAnimationFrame(raf.current);
      raf.current = null;
    },
    []
  );

  return { active: slot.active, invalidate: slot.invalidate };
}
