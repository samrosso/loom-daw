/**
 * The one look every node visualizer paints with ("Solid" direction, see
 * docs/agents/conventions.md's visualizer section): flat filled shapes with a
 * lighter top edge, major grid lines only, scale labels only on hover, color
 * by what the signal carries. Colors come from the --loom-color-* tokens
 * through slotStyle's tokenColor, so the canvas and the overlay share them.
 */
import { tokenColor, tokenPx } from "@/live/overlay/slotStyle";

/** The three visualizer heights, in CSS px of drawing area. */
export const VIZ_HEIGHT = {
  /** Shape previews: oscillator, noise, envelope, LFO. */
  preview: 48,
  /** Responses and waveforms: filter, delay, saturation, sampler. */
  standard: 72,
  /** Meters and editable graphs: scope, spectrum, loudness, parametric EQ. */
  meter: 96,
} as const;

/**
 * Buckets to fetch for a whole-file waveform in a node: more than any node's
 * device-pixel width at normal zooms, so each pixel column gets its own
 * min/max. The native side clamps to [16, 4096].
 */
export const VIZ_WAVE_BUCKETS = 1024;

/** What a curve carries decides its hue. Markers are always neutral. */
export type VizSignal = "audio" | "control" | "midi" | "record" | "capture" | "bypass";

const SIGNAL_TOKEN: Record<VizSignal, string> = {
  audio: "cyan-400",
  control: "purple-400",
  midi: "amber-400",
  record: "red-400",
  capture: "amber-500",
  bypass: "neutral-500",
};

/** Alpha of a solid area under a curve or inside a waveform. */
export const VIZ_FILL_ALPHA = 0.35;
/** Alpha of a waveform's peak body; the RMS core draws fully opaque. */
export const VIZ_WAVE_PEAK_ALPHA = 0.5;
/** Curve edge width in screen px, the same at every canvas zoom. */
export const VIZ_STROKE_SCREEN_PX = 1.25;

export interface VizPalette {
  grid: string;
  zero: string;
  label: string;
  marker: string;
  markerSoft: string;
  /** Darkens a region a node does not play (before Start, after End). */
  shade: string;
  /** The translucent backing behind a hover label. */
  chip: string;
}

let palette: VizPalette | null = null;

export function vizPalette(): VizPalette {
  palette ??= {
    grid: tokenColor("neutral-50", 0.1),
    zero: tokenColor("neutral-50", 0.2),
    label: tokenColor("neutral-50", 0.5),
    marker: tokenColor("neutral-100", 0.85),
    markerSoft: tokenColor("neutral-100", 0.35),
    shade: tokenColor("neutral-950", 0.5),
    chip: tokenColor("neutral-950", 0.5),
  };
  return palette;
}

const edgeCache = new Map<string, string>();

/** A signal's solid color, optionally with alpha. */
export function vizColor(signal: VizSignal, alpha?: number): string {
  return tokenColor(SIGNAL_TOKEN[signal], alpha);
}

/** A signal's top-edge color: its hue lifted toward white, so the edge reads over its own fill. */
export function vizEdgeColor(signal: VizSignal): string {
  let c = edgeCache.get(signal);
  if (c === undefined) {
    const base = vizColor(signal);
    const m = /rgb\((\d+) (\d+) (\d+)/.exec(base);
    c = m === null ? base : `rgb(${m.slice(1, 4).map((v) => Math.round(+v + (255 - +v) * 0.35)).join(" ")})`;
    edgeCache.set(signal, c);
  }
  return c;
}

/** The hover label font, the app's xs mono: labels here are numbers. */
export function vizLabelFont(): string {
  return `500 ${tokenPx("font-size-xs") || 9}px "JetBrains Mono", ui-monospace, monospace`;
}
