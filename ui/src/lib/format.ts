/**
 * Display-formatting helpers shared across the whole UI: one function per
 * kind of value (dB, Hz, time, percent, pitch, pan, size...), so the same
 * kind of number reads the same way on every node, knob, tooltip and
 * readout. Every unit except "%" and "°" is separated from its number by a
 * single space ("120 ms", "1.20 kHz", "-3.0 dB").
 *
 * lib/paramFormat.ts maps each native param onto one of these.
 */
import { SIXTEENTHS_PER_BAR, SIXTEENTHS_PER_BEAT } from "@/lib/length/lengthUnits";

// mm:ss — a coarser readout than TransportBar.tsx's own mm:ss.ms transport
// clock (that one's sub-second precision matters for beat-syncing; this one
// is just "how long has this take been running so far"). Clamped at 0
// defensively, same reasoning that file's own formatter uses.
export function formatElapsed(totalSeconds: number): string {
  const clamped = Math.max(0, totalSeconds);
  const minutes = Math.floor(clamped / 60);
  const seconds = Math.floor(clamped % 60);
  return `${String(minutes).padStart(2, "0")}:${String(seconds).padStart(2, "0")}`;
}

// Plain hyphen-minus, the same glyph every meter readout already uses.
const MINUS = "-";

function signed(text: string, value: number, forcePlus: boolean): string {
  if (value < 0) return MINUS + text;
  return forcePlus && value > 0 ? `+${text}` : text;
}

// Rounds first so a value that displays as zero never shows a sign.
function roundTo(value: number, decimals: number): number {
  const f = 10 ** decimals;
  const r = Math.round(value * f) / f;
  return r === 0 ? 0 : r;
}

// Fewer decimals as the magnitude grows: 1.25, 12.5, 125.
function adaptiveDecimals(abs: number): number {
  if (abs < 10) return 2;
  if (abs < 100) return 1;
  return 0;
}

export function formatNumber(value: number): string {
  const d = adaptiveDecimals(Math.abs(value));
  const r = roundTo(value, d);
  return signed(Math.abs(r).toFixed(d), r, false);
}

// `silent` renders the value as -inf: a range whose floor means true
// silence (ModulatableParam.h's DecibelRange::silentAtMin).
export function formatDb(db: number, options: { silent?: boolean } = {}): string {
  if (options.silent || !Number.isFinite(db)) return `${MINUS}∞ dB`;
  const r = roundTo(db, 1);
  return `${signed(Math.abs(r).toFixed(1), r, true)} dB`;
}

export function formatHz(hz: number): string {
  if (Math.abs(hz) >= 1000) {
    const k = hz / 1000;
    const d = Math.abs(k) < 10 ? 2 : 1;
    return `${signed(Math.abs(roundTo(k, d)).toFixed(d), k, false)} kHz`;
  }
  return `${formatNumber(hz)} Hz`;
}

// Time given in milliseconds. Switches to seconds from 1 s up.
export function formatMs(ms: number): string {
  const abs = Math.abs(ms);
  if (abs >= 1000) return formatSeconds(ms / 1000);
  const d = abs < 10 ? 1 : 0;
  const r = roundTo(ms, d);
  if (r === 0) return "0 ms";
  if (Math.abs(r) >= 1000) return formatSeconds(r / 1000);
  return `${signed(Math.abs(r).toFixed(d), r, false)} ms`;
}

// Time given in seconds. Below 1 s it reads in ms.
export function formatSeconds(seconds: number): string {
  if (!Number.isFinite(seconds)) return "0 ms";
  if (Math.abs(seconds) < 1) return formatMs(seconds * 1000);
  const d = Math.abs(seconds) < 10 ? 2 : 1;
  const r = roundTo(seconds, d);
  return `${signed(Math.abs(r).toFixed(d), r, false)} s`;
}

// A musical length in beats as Bars.Beat.16th counts, the split LengthField
// shows: 6.5 beats reads "1.2.2". Floors to the sixteenth, so a take in
// progress never reads ahead of itself.
export function formatBarsBeat16(beats: number): string {
  const ticks = Math.max(0, Math.floor(beats * SIXTEENTHS_PER_BEAT + 1e-6));
  const bars = Math.floor(ticks / SIXTEENTHS_PER_BAR);
  const rem = ticks - bars * SIXTEENTHS_PER_BAR;
  const beat = Math.floor(rem / SIXTEENTHS_PER_BEAT);
  return `${bars}.${beat}.${rem - beat * SIXTEENTHS_PER_BEAT}`;
}

// A 0..1 fraction shown as a whole percent. `signedPlus` adds "+" to
// positive values, for bipolar amounts.
export function formatPercent(fraction: number, signedPlus = false): string {
  return formatPercentValue(fraction * 100, signedPlus);
}

// A value already expressed in percent (e.g. Delay's 0..95 Feedback).
export function formatPercentValue(percent: number, signedPlus = false): string {
  const r = roundTo(percent, 0);
  return `${signed(Math.abs(r).toFixed(0), r, signedPlus)}%`;
}

// Whole semitones read as "+7 st"; a fractional tune keeps two decimals.
export function formatSemitones(st: number): string {
  const d = Number.isInteger(roundTo(st, 2)) ? 0 : 2;
  const r = roundTo(st, d);
  return `${signed(Math.abs(r).toFixed(d), r, true)} st`;
}

export function formatCents(cents: number): string {
  const r = roundTo(cents, 0);
  return `${signed(Math.abs(r).toFixed(0), r, true)} ct`;
}

// A frequency ratio: three decimals, so one semitone (1.059) reads.
export function formatPitchRatio(ratio: number): string {
  return `×${ratio.toFixed(3)}`;
}

// A 0..1 cycle fraction shown in degrees.
export function formatDegrees(fraction: number): string {
  return `${roundTo(fraction * 360, 0).toFixed(0)}°`;
}

// -1..1 stereo position: "50L", "C", "50R".
export function formatPan(pan: number): string {
  const r = roundTo(pan * 100, 0);
  if (r === 0) return "C";
  return r < 0 ? `${-r}L` : `${r}R`;
}

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

// A MIDI note number as a note name. MIDI 60 is "C3", the convention
// Cubase, Logic, Ableton and Bitwig default to, not scientific "C4".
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
