/** RGB helpers for the Signal Field. Channels are 0..1. */

export type Rgb = [number, number, number];

export function hexToRgb01(hex: string): Rgb {
  return [parseInt(hex.slice(1, 3), 16) / 255, parseInt(hex.slice(3, 5), 16) / 255, parseInt(hex.slice(5, 7), 16) / 255];
}

export function clamp01(x: number): number {
  return Math.min(1, Math.max(0, x));
}
