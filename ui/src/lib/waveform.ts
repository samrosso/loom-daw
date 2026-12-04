/**
 * The SVG waveform path the AudioLoop editor's clips and the file browser
 * preview draw: one closed polygon tracing maxPeaks left-to-right then
 * minPeaks right-to-left (the classic filled-waveform envelope shape, one
 * path so it fills as one solid region). `left`/`margin` let a caller draw
 * a peaks array into a sub-region of a larger SVG (an AudioLoop clip
 * positioned within its track's own timeline).
 *
 * Node visualizers no longer use it: they draw one column per device pixel
 * on canvas (lib/viz/vizDraw.ts's vizWaveform), which keeps transients sharp.
 * The look here is nodes.css's "Shared audio waveform" section.
 */
import { clamp } from "@/nodes/pianoRollShared";

export function waveformEnvelopePath(
  minPeaks: number[],
  maxPeaks: number[],
  // `gain` (linear, not dB) scales every peak before it's drawn — a caller
  // with a per-clip gainDb (AudioLoop's own clips) passes 10^(gainDb/20) so
  // the drawn envelope's height actually reflects the clip's own gain
  // instead of always tracing the raw decoded peaks. Defaults to 1 (no
  // scaling) for every other caller (SamplerNode/RecorderNode), which have
  // no per-clip gain of their own to reflect.
  opts: { left?: number; width: number; height: number; margin?: number; gain?: number }
): string {
  const { left = 0, width, height, margin = 0, gain = 1 } = opts;
  const n = maxPeaks.length;
  if (n === 0) return "";

  const stepX = width / Math.max(1, n - 1);
  const amp = height / 2 - margin;
  const mid = height / 2;
  const y = (v: number) => (mid - clamp(v * gain, -1, 1) * amp).toFixed(1);

  const top = maxPeaks.map((v, i) => `${i === 0 ? "M" : "L"}${(left + i * stepX).toFixed(1)},${y(v)}`);
  const bottom = minPeaks.map((v, i) => `L${(left + i * stepX).toFixed(1)},${y(v)}`).reverse();
  return [...top, ...bottom, "Z"].join(" ");
}
