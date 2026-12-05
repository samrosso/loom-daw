/**
 * Per-node Meter state, kept outside its views.
 * Tab switches unmount views, which would lose latches.
 * One session per node steps on every push.
 * Dropped only once unmounted and removed from graph.
 * Collapsed groups therefore keep it. Nothing persists.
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

// 240 buckets of 500ms: two minutes of short-term.
// Buckets without a push hold NaN, drawn as gaps.
export const LOUDNESS_BUCKET_MS = 500;
export const LOUDNESS_BUCKETS = 240;

export interface LoudnessHistory {
  values: Float32Array;
  // Newest ring index and absolute bucket number. -1 when empty.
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

/** Bucket `i`, counted from the oldest. */
export function loudnessAt(h: LoudnessHistory, i: number): number {
  return h.values[(h.head + 1 + i) % LOUDNESS_BUCKETS];
}

/** Holds the LOWEST correlation: drops reveal phase problems. */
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

// Spectrogram color ramp from theme tokens.
// The table rebuilds only when the accent changes.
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

// Bitmap size until a view resizes it.
const SPECTROGRAM_DEFAULT_W = 256;
const SPECTROGRAM_DEFAULT_H = 128;

export interface MeterSession {
  nodeId: number;
  source: LevelSource;
  level: AdvancedMeterState;
  loudness: LoudnessHistory;
  correlationHold: (value: number) => number;
  correlationHeld: number;
  // Off-screen scrolling bitmap, created on first push.
  spectrogram: HTMLCanvasElement | null;
  // Bumped per new column, signalling views to copy.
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
  // Scroll left 1px. Band 0 goes at the bottom.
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

/** Resizes the bitmap, scaling history rather than dropping it. */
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
 * Ref-counted, so double mounts never double-subscribe.
 * The last release drops only removed nodes.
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
