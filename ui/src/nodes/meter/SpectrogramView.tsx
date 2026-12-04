/**
 * Spectrogram view, a canvas on purpose.
 * SVG would need about 19,000 rects at 30Hz.
 * The bitmap lives in meterSession.ts, surviving tab switches.
 */
import { useEffect, useRef } from "react";
import { useLiveFrame, useLiveSelector } from "@/live/useLive";
import { resizeSpectrogram, type MeterSession } from "@/nodes/meter/meterSession";

// The frequency axis: bands are log-spaced 20Hz..20kHz, low at the bottom.
const FREQ_TICKS = [100, 1000, 10000] as const;
const freqFromBottom = (hz: number) => Math.log(hz / 20) / Math.log(20000 / 20);

export function SpectrogramView({ nodeId, session }: { nodeId: number; session: MeterSession }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hasBands = useLiveSelector("meterNodeState", nodeId, (m) => (m?.bands?.length ?? 0) > 0);
  const copied = useRef(-1);

  // Copies the session's off-screen bitmap onto this canvas.
  const copy = () => {
    const canvas = canvasRef.current;
    const src = session.spectrogram;
    if (!canvas || !src) return;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    ctx.drawImage(src, 0, 0, canvas.width, canvas.height);
    copied.current = session.spectrogramColumns;
  };

  // Matches canvas and session bitmap to CSS size.
  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const observer = new ResizeObserver((entries) => {
      const entry = entries[0];
      if (!entry) return;
      const width = Math.max(1, Math.round(entry.contentRect.width));
      const height = Math.max(1, Math.round(entry.contentRect.height));
      if (canvas.width !== width || canvas.height !== height) {
        canvas.width = width;
        canvas.height = height;
      }
      resizeSpectrogram(session, width, height);
      copy();
    });
    observer.observe(canvas);
    return () => observer.disconnect();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [session]);

  useLiveFrame([{ channel: "meterNodeState", key: nodeId }], () => {
    if (copied.current !== session.spectrogramColumns) copy();
  });

  return (
    <div className="spectrogram-view">
      <canvas ref={canvasRef} className="spectrogram-view__canvas node-box__visualizer" />
      <div className="spectrogram-view__axis" aria-hidden="true">
        {FREQ_TICKS.map((hz) => (
          <span key={hz} className="spectrogram-view__freq" style={{ bottom: `${freqFromBottom(hz) * 100}%` }}>
            {hz >= 1000 ? `${hz / 1000}k` : hz}
          </span>
        ))}
      </div>
      {!hasBands && session.spectrogram === null && (
        <div className="meter-node__stub-view spectrogram-view__overlay">
          <span className="meter-node__stub-view-note">No signal yet</span>
        </div>
      )}
    </div>
  );
}
