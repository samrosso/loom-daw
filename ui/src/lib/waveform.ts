/**
 * Filled SVG waveform for loop clips and file preview.
 * `left` and `margin` place it inside a larger SVG.
 * Node visualizers use vizWaveform on canvas instead.
 */
import { clamp } from "@/nodes/pianoRollShared";

export function waveformEnvelopePath(
  minPeaks: number[],
  maxPeaks: number[],
  // `gain` is linear, so the envelope shows clip gain.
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
