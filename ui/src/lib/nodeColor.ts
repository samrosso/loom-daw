/**
 * Node background color: the canvas context menu's "Color" submenu
 * (ContextMenu.tsx's NodeColorMenu) lets the user pick a per-node accent —
 * a curated palette plus a free-form custom color, per that feature's own
 * brief. Stored as a literal hex string (NodeDescriptor::nodeColor), unlike
 * NoteNode.tsx's own `noteColor`, which is deliberately a token KEY, not a
 * value (see that file's own comment on why a free-form picker was rejected
 * there) — this feature explicitly wants the opposite, so there is no fixed
 * token table to stay opaque against.
 *
 * Applied as CSS custom properties on the React Flow node wrapper itself
 * (store.ts's toFlowNode sets `style`, which @xyflow/react spreads directly
 * onto its own `.react-flow__node` wrapper div) rather than inside any
 * individual node component: custom properties inherit down through
 * children regardless of which component renders them, so nodes.css's
 * shared `.node-box`/`.node-box__header` rules (composed by nearly every
 * node renderer) can read them with zero per-component changes.
 *
 * Both tints are LOW-ratio blends toward the app's own dark neutral
 * background — not the raw picked hue — mirroring NoteNode's own
 * `oklch(var(--note-color) / 0.1)` body treatment: every existing on-node
 * color (param text, port dots, knob rings) was tuned against a near-black
 * backdrop, so keeping the blended result near-black too is what keeps
 * their contrast intact regardless of which hue gets picked, including an
 * arbitrary custom one this file has no way to curate for. The header tint
 * is blended stronger, so the color reads as a clear per-node accent at a
 * glance, and its own text color is chosen — not fixed — by a real WCAG
 * contrast check against the resulting background, so header legibility
 * never depends on the picked hue's own lightness either.
 */
import type { CSSProperties } from "react";

// A general-purpose, evenly-spaced-hue palette for organizing/labeling
// nodes by color — deliberately independent of this app's existing
// semantic colors (the accent = selected, red = crashed/danger, the
// audio/MIDI/control port colors in portColors.ts, MIDI Learn's amber) so a
// node's own color reads as the user's own choice, not as an accidental
// collision with a meaning the app already assigns elsewhere.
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
  "#78716c", // stone (a muted, low-saturation option)
];

type Rgb = [number, number, number];

// tokens.css's --loom-color-neutral-900/800 (oklch, chroma 0) are exactly
// Tailwind's own neutral-900/neutral-800 values — #171717 / #262626 — so
// these are literal RGB, not an approximation, and match .node-box/
// .node-box__header's own default background exactly.
const BODY_BASE: Rgb = [23, 23, 23];
const HEADER_BASE: Rgb = [38, 38, 38];

// Kept low enough that every existing on-node element's own color (tuned
// against a near-black backdrop) stays legible regardless of the picked
// hue — see this file's own top comment.
const BODY_TINT_RATIO = 0.16;
const HEADER_TINT_RATIO = 0.45;

const LIGHT_TEXT = "#e5e5e5"; // matches .node-box__header's own default text (neutral-200)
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

// WCAG relative luminance / contrast ratio — used to pick the header's own
// text color per-pick rather than by a fixed lightness cutoff on the hue
// itself, since a lightness-only rule gets some hues wrong (a saturated
// pure blue reads darker to the eye than a same-lightness yellow).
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

// Returns undefined for an absent/invalid color so toFlowNode can omit
// `style` entirely rather than pass an empty object — no inline style at
// all is indistinguishable from "this node has never had a color," and
// avoids adding an object identity that would otherwise change every
// refresh() even when nothing did.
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
