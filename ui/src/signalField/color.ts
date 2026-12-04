/**
 * Minimal RGB helpers for the Signal Field background. The dye color is now
 * fixed per kind (the wire's own port color, no signal-driven hue), so all
 * that is left here is hex parsing and a scalar clamp. Everything stays on
 * a plain 0..1 scale for every channel, matching the rest of this feature's
 * math. The per-kind hue math that used to live here (frequency sweep,
 * pitch gradient, Control sign tint) was removed when the color was fixed —
 * see git history if it is ever wanted back.
 */

export type Rgb = [number, number, number];

export function hexToRgb01(hex: string): Rgb {
  return [parseInt(hex.slice(1, 3), 16) / 255, parseInt(hex.slice(3, 5), 16) / 255, parseInt(hex.slice(5, 7), 16) / 255];
}

export function clamp01(x: number): number {
  return Math.min(1, Math.max(0, x));
}
