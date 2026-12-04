/**
 * Per node color from the context menu, stored as hex.
 * Set as CSS variables on the React Flow wrapper.
 * They inherit, so node components need no changes.
 *
 * Tints stay low over near-black, keeping contrast.
 * Header text color comes from a WCAG contrast check.
 */
import type { CSSProperties } from "react";

// Evenly spaced hues, avoiding clashes with semantic colors.
export const NODE_COLOR_PALETTE: readonly string[] = [
  "#ef4444", // red
  "#f97316", // orange
  "#f59e0b", // amber
  "#eab308", // yellow
  "#84cc16", // lime
  "#22c55e", // green
  "#14b8a6", // teal
  "#06b6d4", // cyan
  "#3b82f6", // blue
  "#6366f1", // indigo
  "#8b5cf6", // violet
  "#d946ef", // fuchsia
  "#ec4899", // pink
  "#78716c", // stone, muted
];

type Rgb = [number, number, number];

// Exactly neutral-900 and 800, matching .node-box defaults.
const BODY_BASE: Rgb = [23, 23, 23];
const HEADER_BASE: Rgb = [38, 38, 38];

// Low enough that node text stays legible.
const BODY_TINT_RATIO = 0.16;
const HEADER_TINT_RATIO = 0.45;

const LIGHT_TEXT = "#e5e5e5"; // .node-box__header's default text
const DARK_TEXT = "#0a0a0a"; // neutral-950

function hexToRgb(hex: string): Rgb | null {
  const match = /^#?([0-9a-f]{6})$/i.exec(hex.trim());
  if (!match) return null;
  const n = parseInt(match[1], 16);
  return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
}

function mix(base: Rgb, color: Rgb, ratio: number): Rgb {
  return [0, 1, 2].map((i) => Math.round(base[i] * (1 - ratio) + color[i] * ratio)) as Rgb;
}

function toRgbString([r, g, b]: Rgb): string {
  return `rgb(${r}, ${g}, ${b})`;
}

// WCAG contrast, not a lightness cutoff: hues differ.
function relativeLuminance([r, g, b]: Rgb): number {
  const linear = (c: number) => {
    const s = c / 255;
    return s <= 0.03928 ? s / 12.92 : Math.pow((s + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b);
}

function contrastRatio(l1: number, l2: number): number {
  const [a, b] = l1 > l2 ? [l1, l2] : [l2, l1];
  return (a + 0.05) / (b + 0.05);
}

function contrastingHeaderText(headerBg: Rgb): string {
  const bgLum = relativeLuminance(headerBg);
  const lightLum = relativeLuminance(hexToRgb(LIGHT_TEXT)!);
  const darkLum = relativeLuminance(hexToRgb(DARK_TEXT)!);
  return contrastRatio(bgLum, lightLum) >= contrastRatio(bgLum, darkLum) ? LIGHT_TEXT : DARK_TEXT;
}

// Undefined omits `style`, so uncolored nodes never churn.
export function nodeColorStyleVars(color: string | undefined): CSSProperties | undefined {
  const rgb = color ? hexToRgb(color) : null;
  if (!rgb) return undefined;

  const headerRgb = mix(HEADER_BASE, rgb, HEADER_TINT_RATIO);
  return {
    "--node-user-body-bg": toRgbString(mix(BODY_BASE, rgb, BODY_TINT_RATIO)),
    "--node-user-header-bg": toRgbString(headerRgb),
    "--node-user-header-text": contrastingHeaderText(headerRgb),
  } as CSSProperties;
}
