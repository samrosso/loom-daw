/**
 * One formatter per value kind, used UI wide.
 * Units take a leading space, except "%" and "°".
 * lib/paramFormat.ts maps params to these.
 */
import { SIXTEENTHS_PER_BAR, SIXTEENTHS_PER_BEAT } from "@/lib/length/lengthUnits";

// mm:ss, coarser than the transport clock. Clamped at 0.
export function formatElapsed(totalSeconds: number): string {
  const clamped = Math.max(0, totalSeconds);
  const minutes = Math.floor(clamped / 60);
  const seconds = Math.floor(clamped % 60);
  return `${String(minutes).padStart(2, "0")}:${String(seconds).padStart(2, "0")}`;
}

// m:ss, rounded to the second. Song and render lengths.
export function formatDuration(seconds: number): string {
  if (!Number.isFinite(seconds) || seconds <= 0) return "0:00";
  const whole = Math.round(seconds);
  return `${Math.floor(whole / 60)}:${(whole % 60).toString().padStart(2, "0")}`;
}

// LoudnessMeter's -100 silence sentinel reads "−∞". No unit.
export function formatLufs(value: number): string {
  return value <= -99 ? "−∞" : value.toFixed(1);
}

// Plain hyphen-minus, like the meter readouts.
const MINUS = "-";

function signed(text: string, value: number, forcePlus: boolean): string {
  if (value < 0) return MINUS + text;
  return forcePlus && value > 0 ? `+${text}` : text;
}

// Round first, so zero never shows a sign.
function roundTo(value: number, decimals: number): number {
  const f = 10 ** decimals;
  const r = Math.round(value * f) / f;
  return r === 0 ? 0 : r;
}

// "+0.25", "-0.25", and zero unsigned.
export function formatSignedFixed(value: number, decimals: number): string {
  const r = roundTo(value, decimals);
  return signed(Math.abs(r).toFixed(decimals), r, true);
}

// Fewer decimals as values grow.
function adaptiveDecimals(abs: number): number {
  if (abs < 10) return 2;
  if (abs < 100) return 1;
  return 0;
}

export function formatNumber(value: number): string {
  let d = adaptiveDecimals(Math.abs(value));
  let r = roundTo(value, d);
  const rounded = adaptiveDecimals(Math.abs(r));
  if (rounded !== d) {
    d = rounded;
    r = roundTo(value, d);
  }
  return signed(Math.abs(r).toFixed(d), r, false);
}

// `silent` shows -inf: see DecibelRange::silentAtMin.
export function formatDb(db: number, options: { silent?: boolean } = {}): string {
  if (options.silent || !Number.isFinite(db)) return `${MINUS}∞ dB`;
  const r = roundTo(db, 1);
  return `${signed(Math.abs(r).toFixed(1), r, true)} dB`;
}

// Picks decimals after rounding, so 9999.6 never reads "10.00".
function scaled(value: number, unit: string): string {
  let d = 2;
  let r = roundTo(value, d);
  if (Math.abs(r) >= 10) {
    d = 1;
    r = roundTo(value, d);
  }
  return `${signed(Math.abs(r).toFixed(d), r, false)} ${unit}`;
}

export function formatHz(hz: number): string {
  if (Math.abs(roundTo(hz, 0)) >= 1000) return scaled(hz / 1000, "kHz");
  return `${formatNumber(hz)} Hz`;
}

// Milliseconds in, seconds shown from 1 s up.
export function formatMs(ms: number): string {
  const abs = Math.abs(ms);
  if (abs >= 1000) return formatSeconds(ms / 1000);
  const d = abs < 10 ? 1 : 0;
  const r = roundTo(ms, d);
  if (r === 0) return "0 ms";
  if (Math.abs(r) >= 1000) return formatSeconds(r / 1000);
  return `${signed(Math.abs(r).toFixed(d), r, false)} ms`;
}

// Seconds in, ms shown below 1 s.
export function formatSeconds(seconds: number): string {
  if (!Number.isFinite(seconds)) return "0 ms";
  if (Math.abs(seconds) < 1) return formatMs(seconds * 1000);
  return scaled(seconds, "s");
}

// Bars.Beat.16th, like LengthField.
// Floors, so live takes never read ahead.
export function formatBarsBeat16(beats: number): string {
  const ticks = Math.max(0, Math.floor(beats * SIXTEENTHS_PER_BEAT + 1e-6));
  const bars = Math.floor(ticks / SIXTEENTHS_PER_BAR);
  const rem = ticks - bars * SIXTEENTHS_PER_BAR;
  const beat = Math.floor(rem / SIXTEENTHS_PER_BEAT);
  return `${bars}.${beat}.${rem - beat * SIXTEENTHS_PER_BEAT}`;
}

// 0..1 as percent. `signedPlus` is for bipolar amounts.
export function formatPercent(fraction: number, signedPlus = false): string {
  return formatPercentValue(fraction * 100, signedPlus);
}

// Input already in percent.
export function formatPercentValue(percent: number, signedPlus = false): string {
  const r = roundTo(percent, 0);
  return `${signed(Math.abs(r).toFixed(0), r, signedPlus)}%`;
}

// "+7 st". Fractions keep two decimals.
export function formatSemitones(st: number): string {
  const d = Number.isInteger(roundTo(st, 2)) ? 0 : 2;
  const r = roundTo(st, d);
  return `${signed(Math.abs(r).toFixed(d), r, true)} st`;
}

export function formatCents(cents: number): string {
  const r = roundTo(cents, 0);
  return `${signed(Math.abs(r).toFixed(0), r, true)} ct`;
}

// Three decimals, so one semitone reads.
export function formatPitchRatio(ratio: number): string {
  return `×${ratio.toFixed(3)}`;
}

// 0..1 cycle as degrees.
export function formatDegrees(fraction: number): string {
  return `${roundTo(fraction * 360, 0).toFixed(0)}°`;
}

// -1..1 as "50L", "C", "50R".
export function formatPan(pan: number): string {
  const r = roundTo(pan * 100, 0);
  if (r === 0) return "C";
  return r < 0 ? `${-r}L` : `${r}R`;
}

export const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

// MIDI 60 is "C3", as major DAWs do.
export function formatPitch(pitch: number): string {
  const p = Math.round(pitch);
  return `${NOTE_NAMES[((p % 12) + 12) % 12]}${Math.floor(p / 12) - 2}`;
}

export function formatRatio(ratio: number): string {
  return `${roundTo(ratio, 1).toFixed(1)}:1`;
}

export function formatBytes(bytes: number): string {
  if (bytes >= 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  if (bytes >= 1024) return `${Math.round(bytes / 1024)} KB`;
  return `${bytes} B`;
}
