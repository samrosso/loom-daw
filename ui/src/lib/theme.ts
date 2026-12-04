/**
 * Accent color: tokens.css builds its scale from one hue.
 * The hue persists in VisualSettings.accentHue.
 * localStorage paints it before that fetch returns.
 */
import { invalidateTokenColors } from "@/live/overlay/slotStyle";
import { notifyVizRescale } from "@/lib/viz/vizRescale";

export const DEFAULT_ACCENT_HUE = 163;

/** Settings swatches, avoiding signal hues. */
export const ACCENT_PRESETS: readonly { name: string; hue: number }[] = [
  { name: "Emerald", hue: 163 },
  { name: "Teal", hue: 182 },
  { name: "Sky", hue: 237 },
  { name: "Blue", hue: 262 },
  { name: "Indigo", hue: 280 },
  { name: "Pink", hue: 345 },
  { name: "Rose", hue: 10 },
  { name: "Orange", hue: 48 },
  { name: "Lime", hue: 128 },
];

const STORAGE_KEY = "loom.accentHue";

export function normalizeAccentHue(hue: number): number {
  if (!Number.isFinite(hue)) return DEFAULT_ACCENT_HUE;
  const wrapped = hue % 360;
  return wrapped < 0 ? wrapped + 360 : wrapped;
}

/** Written on the root, repainting everything. */
export function applyAccentHue(hue: number): void {
  const h = normalizeAccentHue(hue);
  document.documentElement.style.setProperty("--loom-accent-hue", String(h));
  invalidateTokenColors();
  // Repaint every visualizer canvas.
  notifyVizRescale(0);
  try {
    localStorage.setItem(STORAGE_KEY, String(h));
  } catch {
    // Storage may be unavailable. Fetched setting still applies.
  }
}

/** Startup: cached hue until settings load. */
export function applyCachedAccentHue(): void {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw !== null) applyAccentHue(Number(raw));
  } catch {
    // No cache: the tokens.css default stands.
  }
}
