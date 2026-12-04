/**
 * Per-node running state for the Meter node, kept outside its views.
 *
 * Each view used to own its running state: the Level view's max-peak latch,
 * clip baseline and peak holds, the Loudness history, the Spectrogram bitmap,
 * the Correlation hold. A tab switch unmounts the view, so all of it was lost:
 * max reset, clip read 0 on return, histories started empty.
 *
 * Now one session per Meter node owns that state. MeterNode retains it while
 * mounted (useMeterSession) and the session steps itself on every
 * meterNodeState push, whichever view is showing. Views only read and draw.
 * The session is dropped when the last MeterNode for its id unmounts and the
 * node is gone from the graph, so a node hidden inside a collapsed group keeps
 * its session.
 *
 * Nothing here is persisted. Latches and histories are session-only, like the
 * backend's own clip counter.
 */
import { useLayoutEffect } from "react";
import { liveStore } from "@/live/liveStore";
import { tokenColor } from "@/live/overlay/slotStyle";
import { useGraphStore } from "@/store";
import {
  createAdvancedMeterState,
  meterNodeSource,
  stepAdvancedMeter,
  type AdvancedMeterState,
  type LevelSource,
} from "@/nodes/meterShared";

// Loudness history: 240 buckets of 500ms, two minutes. A bucket holds the
// latest short-term reading inside it (short-term is already a 3s window, so
// nothing is lost by sampling it). A bucket with no push in it holds NaN and
// draws as a gap: the node was off screen (no pushes, see setLiveVisibility)
// or nothing changed.
export const LOUDNESS_BUCKET_MS = 500;
export const LOUDNESS_BUCKETS = 240;

export interface LoudnessHistory {
  values: Float32Array;
  // Ring index of the newest bucket, and that bucket's absolute number
  // (time / LOUDNESS_BUCKET_MS). -1 before the first reading.
  head: number;
  bucket: number;
}

export function createLoudnessHistory(): LoudnessHistory {
  return { values: new Float32Array(LOUDNESS_BUCKETS).fill(Number.NaN), head: 0, bucket: -1 };
}

/** Empties the history, for the Loudness view's Reset. */
export function clearLoudnessHistory(h: LoudnessHistory): void {
  h.values.fill(Number.NaN);
  h.head = 0;
  h.bucket = -1;
}

export function pushLoudness(h: LoudnessHistory, nowMs: number, lufs: number): void {
  const b = Math.floor(nowMs / LOUDNESS_BUCKET_MS);
  if (h.bucket < 0) {
    h.bucket = b;
    h.values[h.head] = lufs;
    return;
  }
  if (b <= h.bucket) {
    h.values[h.head] = lufs;
    return;
  }
  const steps = Math.min(b - h.bucket, LOUDNESS_BUCKETS);
  for (let i = 1; i < steps; i++) {
    h.head = (h.head + 1) % LOUDNESS_BUCKETS;
    h.values[h.head] = Number.NaN;
  }
  h.head = (h.head + 1) % LOUDNESS_BUCKETS;
  h.values[h.head] = lufs;
  h.bucket = b;
}

/** Bucket `i` counted from the oldest (0) to the newest (LOUDNESS_BUCKETS - 1). */
export function loudnessAt(h: LoudnessHistory, i: number): number {
  return h.values[(h.head + 1 + i) % LOUDNESS_BUCKETS];
}

/**
 * Correlation hold. Tracks the LOWEST recent reading, not the loudest: for
 * correlation a drop toward -1 is what an engineer watches for (a phase or
 * polarity problem). Snaps to a new minimum, holds, then relaxes back up.
 */
export function createCorrelationHold(holdMs = 1500, relaxPerSec = 0.3): (value: number) => number {
  let held = Number.NaN;
  let heldAt = performance.now();
  let lastTick = heldAt;
  let lastValue = Number.NaN;

  return (value) => {
    if (Number.isNaN(held)) held = value;
    if (value !== lastValue) {
      lastValue = value;
      const now = performance.now();
      const dt = Math.max(0, (now - lastTick) / 1000);
      lastTick = now;

      if (value <= held) {
        held = value;
        heldAt = now;
      } else if (now - heldAt > holdMs) {
        held = Math.min(value, held + relaxPerSec * dt);
      }
    }
    return held;
  };
}

// Spectrogram colour ramp, band value 0..1 to rgb, built from the theme's
// tokens: the sunken ground, the user accent from dark to mid, amber, then
// near-white at the top. A 256-entry table, rebuilt only when the accent
// changes (tokenColor's cache is cleared on a theme or accent change).
const RAMP_STOPS: [number, string][] = [
  [0, "neutral-950"],
  [0.3, "accent-900"],
  [0.55, "accent-500"],
  [0.8, "amber-400"],
  [1, "neutral-50"],
];
let rampKey = "";
let ramp = new Uint8ClampedArray(256 * 3);

function rgbOf(token: string): [number, number, number] {
  const m = /rgba?\((\d+)[ ,]+(\d+)[ ,]+(\d+)/.exec(tokenColor(token));
  return m === null ? [0, 0, 0] : [Number(m[1]), Number(m[2]), Number(m[3])];
}

function spectrogramRamp(): Uint8ClampedArray {
  const key = tokenColor("accent-500");
  if (key === rampKey) return ramp;
  rampKey = key;
  const stops = RAMP_STOPS.map(([at, token]) => [at, ...rgbOf(token)] as const);
  ramp = new Uint8ClampedArray(256 * 3);
  for (let i = 0; i < 256; i++) {
    const v = i / 255;
    let k = 0;
    while (k < stops.length - 2 && v > stops[k + 1][0]) k++;
    const lo = stops[k];
    const hi = stops[k + 1];
    const t = (v - lo[0]) / (hi[0] - lo[0] || 1);
    for (let c = 0; c < 3; c++) ramp[i * 3 + c] = lo[c + 1] + (hi[c + 1] - lo[c + 1]) * t;
  }
  return ramp;
}

// Size of the off-screen spectrogram bitmap before any view has asked for
// one. A view resizes it to its own pixel size (resizeSpectrogram).
const SPECTROGRAM_DEFAULT_W = 256;
const SPECTROGRAM_DEFAULT_H = 128;

export interface MeterSession {
  nodeId: number;
  source: LevelSource;
  level: AdvancedMeterState;
  loudness: LoudnessHistory;
  correlationHold: (value: number) => number;
  correlationHeld: number;
  // Off-screen scrolling bitmap, one column per bands push. Created on the
  // first bands push. The Spectrogram view copies it to its own canvas.
  spectrogram: HTMLCanvasElement | null;
  // Bumped on each new spectrogram column, so a view knows to copy.
  spectrogramColumns: number;
  // The reusable 1px column image.
  column: ImageData | null;
  retains: number;
  unsubscribe: (() => void) | null;
}

const sessions = new Map<number, MeterSession>();

export function getMeterSession(nodeId: number): MeterSession {
  let s = sessions.get(nodeId);
  if (s === undefined) {
    s = {
      nodeId,
      source: meterNodeSource(nodeId),
      level: createAdvancedMeterState(),
      loudness: createLoudnessHistory(),
      correlationHold: createCorrelationHold(),
      correlationHeld: 0,
      spectrogram: null,
      spectrogramColumns: 0,
      column: null,
      retains: 0,
      unsubscribe: null,
    };
    sessions.set(nodeId, s);
  }
  return s;
}

/** True when a session exists for this node id. For the self-test. */
export function hasMeterSession(nodeId: number): boolean {
  return sessions.has(nodeId);
}

function paintSpectrogramColumn(s: MeterSession, bands: readonly number[]): void {
  if (s.spectrogram === null) {
    s.spectrogram = document.createElement("canvas");
    s.spectrogram.width = SPECTROGRAM_DEFAULT_W;
    s.spectrogram.height = SPECTROGRAM_DEFAULT_H;
  }
  const canvas = s.spectrogram;
  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  const { width, height } = canvas;
  // Scroll left one pixel, then write the new column on the right as one
  // 1px-wide image. Low frequency (band 0) at the bottom.
  ctx.drawImage(canvas, 1, 0, width - 1, height, 0, 0, width - 1, height);
  if (s.column === null || s.column.height !== height) s.column = ctx.createImageData(1, height);
  const px = s.column.data;
  const lut = spectrogramRamp();
  const n = bands.length;
  for (let y = 0; y < height; y++) {
    const band = Math.min(n - 1, Math.floor(((height - 1 - y) / height) * n));
    const v = Math.max(0, Math.min(1, bands[band]));
    const i = Math.round(v * 255) * 3;
    px[y * 4] = lut[i];
    px[y * 4 + 1] = lut[i + 1];
    px[y * 4 + 2] = lut[i + 2];
    px[y * 4 + 3] = 255;
  }
  ctx.putImageData(s.column, width - 1, 0);
  s.spectrogramColumns++;
}

/**
 * Matches the off-screen bitmap to a view's pixel size. The old history is
 * scaled into the new size rather than dropped, so a resize keeps it.
 */
export function resizeSpectrogram(s: MeterSession, width: number, height: number): void {
  const w = Math.max(2, Math.round(width));
  const h = Math.max(2, Math.round(height));
  const old = s.spectrogram;
  if (old !== null && old.width === w && old.height === h) return;
  const next = document.createElement("canvas");
  next.width = w;
  next.height = h;
  if (old !== null) next.getContext("2d")?.drawImage(old, 0, 0, w, h);
  s.spectrogram = next;
}

/** Advances everything the session owns to the node's latest push. */
export function stepMeterSession(s: MeterSession): void {
  const m = liveStore.get("meterNodeState", s.nodeId);
  if (m === undefined) return;
  stepAdvancedMeter(s.level, s.source);
  pushLoudness(s.loudness, performance.now(), m.lufsShortTerm);
  s.correlationHeld = s.correlationHold(m.correlation);
  if (m.bands !== undefined && m.bands.length > 0) paintSpectrogramColumn(s, m.bands);
}

/**
 * Keeps the node's session stepping until the returned release is called.
 * Reference counted, so a double mount (StrictMode, a remount during a group
 * toggle) never double-subscribes. The last release drops the session only if
 * the node is gone from the graph.
 */
export function retainMeterSession(nodeId: number): () => void {
  const s = getMeterSession(nodeId);
  if (s.retains === 0) {
    s.unsubscribe = liveStore.subscribe("meterNodeState", nodeId, () => stepMeterSession(s));
    stepMeterSession(s);
  }
  s.retains++;
  let released = false;
  return () => {
    if (released) return;
    released = true;
    s.retains--;
    if (s.retains > 0) return;
    s.unsubscribe?.();
    s.unsubscribe = null;
    const stillThere = useGraphStore.getState().nodes.some((n) => n.id === String(nodeId));
    if (!stillThere) sessions.delete(nodeId);
  };
}

/** MeterNode's hook: retains the session for the component's lifetime. */
export function useMeterSession(nodeId: number): MeterSession {
  const s = getMeterSession(nodeId);
  useLayoutEffect(() => retainMeterSession(nodeId), [nodeId]);
  return s;
}
