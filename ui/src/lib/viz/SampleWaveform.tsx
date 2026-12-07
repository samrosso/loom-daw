/**
 * Shared pieces of the sample waveform panels.
 * Each node keeps its own drawing and drag rules.
 */
import { useEffect, useMemo, useState, type PointerEvent, type ReactNode } from "react";
import { useGraphStore } from "@/store";
import { clamp } from "@/nodes/pianoRollShared";
import { VIZ_WAVE_BUCKETS } from "@/lib/viz/vizStyle";
import type { SampleWaveformWindow } from "@/types";

export type SampleWaveformState = SampleWaveformWindow | "error" | null;

/** Whole-file peaks, refetched per path. Null while loading. */
export function useSampleWaveform(path: string, reversed = false): SampleWaveformState {
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  const [waveform, setWaveform] = useState<SampleWaveformState>(null);

  useEffect(() => {
    let cancelled = false;
    setWaveform(null);
    void getSampleWaveformWindow(path, 0, 0, VIZ_WAVE_BUCKETS).then((wf) => {
      if (!cancelled) setWaveform(wf.ok ? wf : "error");
    });
    return () => {
      cancelled = true;
    };
  }, [path, getSampleWaveformWindow]);

  // Reversed peaks match the played buffer markers measure.
  return useMemo(() => {
    if (!reversed || waveform === null || waveform === "error") return waveform;
    return { ...waveform, minPeaks: [...waveform.minPeaks].reverse(), maxPeaks: [...waveform.maxPeaks].reverse() };
  }, [waveform, reversed]);
}

/** Dashed box in place of a waveform. `height` excludes the border. */
export function WaveformPlaceholder({
  height,
  className,
  children,
}: {
  height: number;
  className?: string;
  children: ReactNode;
}) {
  return (
    <div className={`waveform-placeholder${className ? ` ${className}` : ""}`} style={{ height: height + 2 }}>
      {children}
    </div>
  );
}

/** The loading or error box for useSampleWaveform. */
export function SampleWaveformStatus({
  state,
  height,
  className,
}: {
  state: "error" | null;
  height: number;
  className?: string;
}) {
  return (
    <WaveformPlaceholder height={height} className={className}>
      {state === "error" ? "Waveform unavailable" : "Loading waveform…"}
    </WaveformPlaceholder>
  );
}

/** Evenly spaced time labels under a waveform. */
export function WaveformTimes({ labels }: { labels: string[] }) {
  return (
    <div className="waveform-times">
      {labels.map((label, i) => (
        <span key={i}>{label}</span>
      ))}
    </div>
  );
}

/** Pointer position as 0..1 fractions of the element. */
export function pointerFraction(e: PointerEvent<Element>): { x: number; y: number } {
  const rect = e.currentTarget.getBoundingClientRect();
  return {
    x: clamp((e.clientX - rect.left) / rect.width, 0, 1),
    y: clamp((e.clientY - rect.top) / rect.height, 0, 1),
  };
}
