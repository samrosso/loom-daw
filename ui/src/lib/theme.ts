/**
 * The accent color: selection, focus and every "on" state across the app.
 * tokens.css builds the whole --loom-color-accent-* scale from one OKLCH hue,
 * --loom-accent-hue, at the emerald scale's lightness and chroma, so any hue
 * reads the same. The hue persists in AppSettings (VisualSettings.accentHue);
 * a copy in localStorage paints the right accent before that fetch returns.
 */
import { invalidateTokenColors } from "@/live/overlay/slotStyle";
import { notifyVizRescale } from "@/lib/viz/vizRescale";

export const DEFAULT_ACCENT_HUE = 163;

/**
 * The Settings swatches. Hues that would read as a signal are left out:
 * cyan is audio, amber is MIDI, purple is control and modulation. The hue
 * slider beside them still reaches every hue.
 */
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

/** Writes the hue on the root, so every rule and the next canvas paint pick it up. */
export function applyAccentHue(hue: number): void {
  const h = normalizeAccentHue(hue);
  document.documentElement.style.setProperty("--loom-accent-hue", String(h));
  invalidateTokenColors();
  // Every visualizer canvas repaints, picking up the new accent.
  notifyVizRescale(0);
  try {
    localStorage.setItem(STORAGE_KEY, String(h));
  } catch {
    // Storage can be unavailable; the fetched setting still applies.
  }
}

/** Startup: the last hue this machine used, until the settings fetch lands. */
export function applyCachedAccentHue(): void {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw !== null) applyAccentHue(Number(raw));
  } catch {
    // No cached hue: tokens.css's default stands.
  }
}
