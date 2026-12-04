/**
 * Pure helpers for the Arrangement panel: layout math, snapping, and every
 * edit as a function from one Arrangement to the next. No React, no store,
 * no bridge. Each edit returns a fresh object; the caller previews it
 * locally and commits it once through store.commitArrangement, which hands
 * it to ProjectController::setArrangement for normalization.
 *
 * Model: switch lanes (one per switch, gaps are Off) and automation lanes
 * (one per knob, each clip a curve, gaps keep the knob value) in one
 * ordered list, free clips on each, an explicit song end, and purely
 * visual named markers. A lane is addressed by its key (laneKey), since a
 * node can own a switch lane and several automation lanes.
 *
 * Beats everywhere. Bars follow the meter map (beatsPerBar for bar 1, then
 * meterChanges), N/4 only, so every bar line is a whole beat. Time follows
 * the tempo map (the project tempo at beat 0, then tempoPoints), the same
 * math TempoMap.h does on the backend.
 */
import { reframePoints } from "@/arrangement/automationMath";
import { NODE_COLOR_PALETTE } from "@/lib/nodeColor";
import {
  ARRANGEMENT_LIMITS,
  type Arrangement,
  type ArrangementAutomationPoint,
  type ArrangementClip,
  type ArrangementLane,
  type ArrangementMarker,
  type ArrangementMeterChange,
  type ArrangementSegmentKind,
  type ArrangementTempoPoint,
} from "@/types";

/** The song end a project with no song gets: mirrors defaultArrangementSongBars. */
export const DEFAULT_SONG_BARS = 8;

/**
 * Colors a new marker cycles through: the node color palette without
 * violet, too close to the purple of control and modulation. Same rule as the backend's
 * pickArrangementLaneColour.
 */
const MARKER_COLOURS = NODE_COLOR_PALETTE.filter((c) => c !== "#8b5cf6");

const EPS = 1e-6;

export const SNAP_OPTIONS = [
  { value: 0, label: "1 bar" },
  { value: 1, label: "1/2 bar" },
  { value: 2, label: "1 beat" },
  { value: 3, label: "1/2 beat" },
  { value: 4, label: "1/4 beat" },
  { value: 5, label: "1/8 beat" },
  { value: 6, label: "1/16 beat" },
];

export function snapTo(beats: number, step: number): number {
  return Math.round(beats / step) * step;
}

export function snapFloor(beats: number, step: number): number {
  return Math.floor(beats / step + EPS) * step;
}

export function snapCeil(beats: number, step: number): number {
  return Math.ceil(beats / step - EPS) * step;
}

// --- meter --------------------------------------------------------------------
// Mirrors ArrangementTypes.h's arrangementBeatOfBar/arrangementBarAt: walk the
// changes in order, skipping any at or before the bar already reached.

// Beats are quarter notes in every meter: a 7/8 bar is 3.5 beats long. Only
// the beat grid, the snap's "1 beat" and the beat dots count in the meter's
// own unit, 4 / denominator beats (TempoMap.h's DESIGN NOTE).

export type MeterSource = Pick<Arrangement, "beatsPerBar" | "beatUnit" | "meterChanges">;

export function clampNumerator(n: number): number {
  const v = Math.round(n);
  if (!Number.isFinite(v)) return 4;
  return Math.max(ARRANGEMENT_LIMITS.minNumerator, Math.min(ARRANGEMENT_LIMITS.maxNumerator, v));
}

/** The nearest of 2, 4, 8 and 16, like tempoMapLimits::clampDenominator. Absent reads as 4. */
export function clampDenominator(d: number | undefined): number {
  const v = Math.round(d ?? 4);
  if (!Number.isFinite(v)) return 4;
  return v >= 12 ? 16 : v >= 6 ? 8 : v >= 3 ? 4 : 2;
}

/** The meters offered first in the time signature menus, as [numerator, denominator]. */
export const COMMON_METERS: readonly (readonly [number, number])[] = [
  [2, 4], [3, 4], [4, 4], [5, 4], [7, 4],
  [3, 8], [5, 8], [6, 8], [7, 8], [9, 8], [11, 8], [12, 8],
];

/** A meter as people write it: "7/8". */
export function formatMeter(numerator: number, denominator: number): string {
  return `${numerator}/${denominator}`;
}

interface Meter {
  numerator: number;
  denominator: number;
  length: number;   // beats
}

function meterOf(numerator: number, denominator: number | undefined): Meter {
  const n = clampNumerator(numerator);
  const d = clampDenominator(denominator);
  return { numerator: n, denominator: d, length: (n * 4) / d };
}

export interface BarInfo {
  bar: number;          // 0-based
  start: number;        // beats
  beats: number;        // the bar's length, in quarter-note beats
  numerator: number;
  denominator: number;
  unit: number;         // one count of the meter, in beats: 0.5 in 7/8
}

/** Where bar `bar` (0-based) starts. */
export function beatOfBar(a: MeterSource, bar: number): number {
  let fromBar = 0;
  let fromBeat = 0;
  let length = meterOf(a.beatsPerBar, a.beatUnit).length;
  for (const m of a.meterChanges) {
    if (m.bar <= fromBar) continue;
    if (m.bar > bar) break;
    fromBeat += (m.bar - fromBar) * length;
    fromBar = m.bar;
    length = meterOf(m.numerator, m.denominator).length;
  }
  return fromBeat + (Math.max(0, bar) - fromBar) * length;
}

/** The bar `beats` lies in. A hair short of a bar line counts as that bar. */
export function barAt(a: MeterSource, beats: number): BarInfo {
  const b = Math.max(0, beats);
  let fromBar = 0;
  let fromBeat = 0;
  let meter = meterOf(a.beatsPerBar, a.beatUnit);
  for (const m of a.meterChanges) {
    if (m.bar <= fromBar) continue;
    const at = fromBeat + (m.bar - fromBar) * meter.length;
    if (at > b + EPS) break;
    fromBeat = at;
    fromBar = m.bar;
    meter = meterOf(m.numerator, m.denominator);
  }
  const into = Math.max(0, Math.floor((b - fromBeat) / meter.length + EPS));
  return {
    bar: fromBar + into,
    start: fromBeat + into * meter.length,
    beats: meter.length,
    numerator: meter.numerator,
    denominator: meter.denominator,
    unit: 4 / meter.denominator,
  };
}

/** The first bar line at or after `beats`. */
export function barCeil(a: MeterSource, beats: number): number {
  const bar = barAt(a, beats);
  return bar.start >= beats - EPS ? bar.start : bar.start + bar.beats;
}

/** A bar position for people: "bar 5", fractional when off a line ("bar 5.5"). */
export function barNumberAt(a: MeterSource, beats: number): number {
  const bar = barAt(a, beats);
  return Math.round((bar.bar + 1 + (beats - bar.start) / bar.beats) * 100) / 100;
}

export interface MeterSegment {
  startBar: number;
  start: number;        // beats
  beats: number;        // bar length, in beats
  numerator: number;
  denominator: number;
  unit: number;         // one count, in beats
  end: number;          // the next segment's start, Infinity for the last
}

function segmentOf(startBar: number, start: number, numerator: number, denominator: number | undefined): MeterSegment {
  const m = meterOf(numerator, denominator);
  return { startBar, start, beats: m.length, numerator: m.numerator, denominator: m.denominator, unit: 4 / m.denominator, end: Infinity };
}

/** The meter map as runs of equal bars, for the grid and the ruler. */
export function meterSegments(a: MeterSource): MeterSegment[] {
  const segs: MeterSegment[] = [segmentOf(0, 0, a.beatsPerBar, a.beatUnit)];
  for (const m of a.meterChanges) {
    const prev = segs[segs.length - 1];
    if (m.bar <= prev.startBar) continue;
    const start = prev.start + (m.bar - prev.startBar) * prev.beats;
    prev.end = start;
    segs.push(segmentOf(m.bar, start, m.numerator, m.denominator));
  }
  return segs;
}

/** Snap step at `beats` for ArrangementState.snap: a bar, half a bar, one count of the meter, then halves of a count down to a 16th. */
export function snapStepAt(a: MeterSource & Pick<Arrangement, "snap">, beats: number): number {
  return stepInBar(a.snap, barAt(a, beats));
}

function stepInBar(snap: number, bar: Pick<BarInfo, "beats" | "unit">): number {
  switch (snap) {
    case 1: return bar.beats / 2;
    case 2: return bar.unit;
    case 3: return bar.unit / 2;
    case 4: return bar.unit / 4;
    case 5: return bar.unit / 8;
    case 6: return bar.unit / 16;
    default: return bar.beats;
  }
}

/**
 * The grid the panel snaps to: snap steps counted from each bar's own
 * start, so "1/2 bar" in 3/4 is every 1.5 beats and every bar line is on
 * the grid whatever the meter.
 */
export interface SnapGrid {
  step: number;                       // the step at bar 1, for minimum lengths
  stepAt: (beats: number) => number;
  snap: (beats: number) => number;    // nearest
  floor: (beats: number) => number;
  ceil: (beats: number) => number;
  // Nearest line of the step split in `divisions`, also counted from the
  // bar's start: automation points snap to quarter steps.
  snapFine: (beats: number, divisions: number) => number;
}

export function snapGrid(a: MeterSource & Pick<Arrangement, "snap">): SnapGrid {
  const at = (beats: number) => {
    const bar = barAt(a, beats);
    const step = stepInBar(a.snap, bar);
    return { bar, step, k: (beats - bar.start) / step };
  };
  const clampToBar = (bar: BarInfo, beats: number) => Math.min(bar.start + bar.beats, beats);
  return {
    step: snapStepAt(a, 0),
    stepAt: (beats) => at(beats).step,
    snap: (beats) => {
      if (beats < 0) return snapTo(beats, snapStepAt(a, 0));
      const { bar, step, k } = at(beats);
      return clampToBar(bar, bar.start + Math.round(k) * step);
    },
    floor: (beats) => {
      if (beats < 0) return snapFloor(beats, snapStepAt(a, 0));
      const { bar, step, k } = at(beats);
      return bar.start + Math.floor(k + EPS) * step;
    },
    ceil: (beats) => {
      if (beats < 0) return snapCeil(beats, snapStepAt(a, 0));
      const { bar, step, k } = at(beats);
      return clampToBar(bar, bar.start + Math.ceil(k - EPS) * step);
    },
    snapFine: (beats, divisions) => {
      if (beats < 0) return snapTo(beats, snapStepAt(a, 0) / divisions);
      const { bar, step, k } = at(beats);
      return clampToBar(bar, bar.start + Math.round(k * divisions) * (step / divisions));
    },
  };
}

/** The furthest beat the song may reach: maxSongBars bars, through the meter. */
export function maxSongBeats(a: MeterSource): number {
  return beatOfBar(a, ARRANGEMENT_LIMITS.maxSongBars);
}

// --- time -------------------------------------------------------------------
// Mirrors TempoMap.h: the project tempo at beat 0, then each tempo point
// either jumps (held) or ramps linearly in beats from the previous point.

/** One project tempo, no tempo map: beats convert to seconds linearly. */
export function beatsToSeconds(beats: number, tempo: number): number {
  return tempo > 0 ? (beats * 60) / tempo : 0;
}

interface TempoSegment {
  start: number;     // beats
  seconds: number;   // song time at start
  bpm0: number;
  bpm1: number;      // == bpm0 when held
  end: number;       // next segment's start, Infinity for the last
}

export interface TempoMap {
  secondsAt: (beats: number) => number;
  beatAt: (seconds: number) => number;
  bpmAt: (beats: number) => number;
  minBpm: number;
  maxBpm: number;
  constant: boolean;
}

function segmentSeconds(seg: TempoSegment, beatsIn: number): number {
  const ramp = Math.abs(seg.bpm1 - seg.bpm0) > 1e-9 && Number.isFinite(seg.end);
  if (ramp && beatsIn > 0) {
    const k = (seg.bpm1 - seg.bpm0) / (seg.end - seg.start);
    return (60 / k) * Math.log((seg.bpm0 + k * beatsIn) / seg.bpm0);
  }
  return (beatsIn * 60) / seg.bpm0;
}

/** `points` sorted by start, every start > 0 (the backend's normalization guarantees both). */
export function buildTempoMap(baseBpm: number, points: readonly ArrangementTempoPoint[]): TempoMap {
  const base = baseBpm > 0 && Number.isFinite(baseBpm) ? baseBpm : 120;
  const segs: TempoSegment[] = [{ start: 0, seconds: 0, bpm0: base, bpm1: base, end: Infinity }];
  for (const p of points) {
    const prev = segs[segs.length - 1];
    if (!(p.start > prev.start)) continue;
    prev.end = p.start;
    prev.bpm1 = p.ramp ? p.bpm : prev.bpm0;
    const seconds = prev.seconds + segmentSeconds(prev, p.start - prev.start);
    segs.push({ start: p.start, seconds, bpm0: p.bpm, bpm1: p.bpm, end: Infinity });
  }

  const byBeat = (beats: number) => {
    let i = 0;
    while (i + 1 < segs.length && segs[i + 1].start <= beats) i++;
    return segs[i];
  };
  const bpms = segs.flatMap((s) => [s.bpm0, s.bpm1]);

  return {
    constant: segs.length === 1,
    minBpm: Math.min(...bpms),
    maxBpm: Math.max(...bpms),
    secondsAt: (beats) => {
      const seg = byBeat(beats);
      return seg.seconds + segmentSeconds(seg, beats - seg.start);
    },
    beatAt: (seconds) => {
      let i = 0;
      while (i + 1 < segs.length && segs[i + 1].seconds <= seconds) i++;
      const seg = segs[i];
      const t = seconds - seg.seconds;
      const ramp = Math.abs(seg.bpm1 - seg.bpm0) > 1e-9 && Number.isFinite(seg.end);
      if (ramp) {
        const k = (seg.bpm1 - seg.bpm0) / (seg.end - seg.start);
        return seg.start + (seg.bpm0 * (Math.exp((k * t) / 60) - 1)) / k;
      }
      return seg.start + (t * seg.bpm0) / 60;
    },
    bpmAt: (beats) => {
      const seg = byBeat(beats);
      if (Math.abs(seg.bpm1 - seg.bpm0) <= 1e-9 || !Number.isFinite(seg.end)) return seg.bpm0;
      return seg.bpm0 + ((seg.bpm1 - seg.bpm0) * Math.max(0, beats - seg.start)) / (seg.end - seg.start);
    },
  };
}

/**
 * The tempo points the transport is playing: all of them while the song
 * plays its arrangement, none with no song or while Live (same gate as
 * ProjectController::republishArrangement).
 */
export function tempoPointsInEffect(a: Arrangement, liveMode: boolean): readonly ArrangementTempoPoint[] {
  return hasSong(a) && !liveMode ? a.tempoPoints : NO_TEMPO_POINTS;
}

// One shared empty list, so a memo keyed on the points stays put.
const NO_TEMPO_POINTS: readonly ArrangementTempoPoint[] = [];

/** m:ss, or m:ss.d with `tenths`. Negative input reads as 0. */
export function formatClock(seconds: number, tenths = false): string {
  const total = Math.max(0, seconds);
  if (tenths) {
    const d = Math.floor(total * 10 + 1e-6);
    const m = Math.floor(d / 600);
    const s = Math.floor((d % 600) / 10);
    return `${m}:${String(s).padStart(2, "0")}.${d % 10}`;
  }
  const whole = Math.floor(total + 1e-6);
  return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, "0")}`;
}

/**
 * Playhead readout: bar.count from 1 through the meter map, counted in the
 * meter's own unit (1 to 7 in 7/8), then m:ss.d through the tempo map.
 */
export function formatPosition(ppq: number, a: MeterSource, map: TempoMap): string {
  const beats = Math.max(0, ppq);
  const bar = barAt(a, beats);
  const count = Math.floor((beats - bar.start) / bar.unit + EPS) + 1;
  return `${bar.bar + 1}.${Math.min(count, bar.numerator)}  ${formatClock(map.secondsAt(beats), true)}`;
}

// Below a second the labels read in tenths (formatClock's `tenths`).
const CLOCK_STEPS_SECONDS = [0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600];

/** The smallest "round" time step whose labels sit at least `minPx` apart. */
export function clockStepSeconds(pxPerBeat: number, tempo: number, minPx: number): number {
  const pxPerSecond = tempo > 0 ? (pxPerBeat * tempo) / 60 : 0;
  if (pxPerSecond <= 0) return CLOCK_STEPS_SECONDS[CLOCK_STEPS_SECONDS.length - 1];
  return CLOCK_STEPS_SECONDS.find((s) => s * pxPerSecond >= minPx) ?? CLOCK_STEPS_SECONDS[CLOCK_STEPS_SECONDS.length - 1];
}

// Every grid division, finest first, with its opacity once fully faded in:
// bars stand out from counts, every 4 bars from single bars. Count levels
// are in counts of the meter (an eighth in 7/8) and bar levels in bars, so
// both scale with the meter and every line lands on the bar grid.
const GRID_LEVELS = [
  { counts: 1 / 16, bars: 0, alpha: 0.02 },
  { counts: 1 / 8, bars: 0, alpha: 0.025 },
  { counts: 1 / 4, bars: 0, alpha: 0.03 },
  { counts: 1 / 2, bars: 0, alpha: 0.04 },
  { counts: 1, bars: 0, alpha: 0.055 },
  { counts: 0, bars: 1, alpha: 0.085 },
  { counts: 0, bars: 4, alpha: 0.11 },
  { counts: 0, bars: 16, alpha: 0.13 },
  { counts: 0, bars: 64, alpha: 0.15 },
];
const GRID_MIN_PX = 8;     // closer than this, a division is hidden
const GRID_FULL_PX = 28;   // this far apart, it is at full opacity

/**
 * The time grid drawn behind the lanes at this zoom: each division fades in
 * as its lines spread out, so zooming never pops lines in or out, and a far
 * zoom-out stays a few coarse lines instead of a solid block.
 */
export function gridLevels(pxPerBeat: number, beatsPerBar = 4, unitBeats = 1): { px: number; alpha: number }[] {
  return GRID_LEVELS.flatMap(({ counts, bars, alpha }) => {
    const px = (counts * unitBeats + bars * beatsPerBar) * pxPerBeat;
    const fade = Math.min(1, (px - GRID_MIN_PX) / (GRID_FULL_PX - GRID_MIN_PX));
    return fade > 0 ? [{ px, alpha: alpha * fade }] : [];
  });
}

/**
 * "nodeId" for a switch or Audio Loop lane (a node is one kind or the
 * other), "nodeId:paramId" for an automation lane. Same keys as arrangement-live.
 */
export function laneKey(lane: Pick<ArrangementLane, "kind" | "nodeId" | "paramId">): string {
  return lane.kind === "automation" ? automationLaneKey(lane.nodeId, lane.paramId) : String(lane.nodeId);
}

export function automationLaneKey(nodeId: number, paramId: number): string {
  return `${nodeId}:${paramId}`;
}

export function findLane(a: Arrangement, key: string): ArrangementLane | undefined {
  return a.lanes.find((l) => laneKey(l) === key);
}

export function findClip(a: Arrangement, key: string, clipId: number): ArrangementClip | undefined {
  return findLane(a, key)?.clips.find((c) => c.id === clipId);
}

export function automationLaneCount(a: Arrangement): number {
  return a.lanes.reduce((n, l) => n + (l.kind === "automation" ? 1 : 0), 0);
}

export function clipEnd(c: ArrangementClip): number {
  return c.start + c.length;
}

export function songLengthBeats(a: Arrangement): number {
  return Math.max(0, a.songEnd);
}

export function hasSong(a: Arrangement): boolean {
  return a.songEnd > 0;
}

/** Furthest point anything reaches: song end, a clip end, a marker, a tempo point or a meter change. */
export function contentEndBeats(a: Arrangement): number {
  let end = songLengthBeats(a);
  for (const lane of a.lanes) for (const c of lane.clips) end = Math.max(end, clipEnd(c));
  for (const m of a.markers) end = Math.max(end, m.start + barAt(a, m.start).beats);
  for (const p of a.tempoPoints) end = Math.max(end, p.start + barAt(a, p.start).beats);
  for (const m of a.meterChanges) end = Math.max(end, beatOfBar(a, m.bar + 1));
  return end;
}

/** The loop region the transport plays, in beats: loopEnd 0 is the whole song. */
export function resolvedLoop(a: Arrangement): { start: number; end: number } {
  const song = songLengthBeats(a);
  if (a.loopEnd <= 0 || a.loopEnd <= a.loopStart) return { start: 0, end: song };
  return { start: a.loopStart, end: Math.min(a.loopEnd, song) };
}

export interface MarkerSpan {
  marker: ArrangementMarker;
  start: number;
  end: number;
}

/** Each marker reaches the next one, or the song end, or one bar when past it. */
export function markerSpans(a: Arrangement): MarkerSpan[] {
  const sorted = [...a.markers].sort((x, y) => x.start - y.start);
  return sorted.map((marker, i) => {
    const next = sorted[i + 1]?.start;
    const fallback = a.songEnd > marker.start + EPS ? a.songEnd : marker.start + barAt(a, marker.start).beats;
    return { marker, start: marker.start, end: next ?? fallback };
  });
}

/** The free span around `beat` on a lane: from the previous clip's end to the next clip's start. Null inside a clip. */
export function gapAt(lane: ArrangementLane, beat: number, ignoreClipId?: number): { start: number; end: number } | null {
  let start = 0;
  let end = Infinity;
  for (const c of lane.clips) {
    if (c.id === ignoreClipId) continue;
    if (clipEnd(c) <= beat + EPS) start = Math.max(start, clipEnd(c));
    else if (c.start >= beat - EPS) end = Math.min(end, c.start);
    else return null;   // beat is inside this clip
  }
  return { start, end };
}

// --- edits -----------------------------------------------------------------

function clone(a: Arrangement): Arrangement {
  return JSON.parse(JSON.stringify(a)) as Arrangement;
}

function mintId(a: Arrangement): number {
  let id = Math.max(1, a.nextId);
  for (const lane of a.lanes) for (const c of lane.clips) id = Math.max(id, c.id + 1);
  for (const m of a.markers) id = Math.max(id, m.id + 1);
  for (const p of a.tempoPoints) id = Math.max(id, p.id + 1);
  for (const m of a.meterChanges) id = Math.max(id, m.id + 1);
  a.nextId = id + 1;
  return id;
}

function sortClips(lane: ArrangementLane) {
  lane.clips.sort((x, y) => x.start - y.start);
}

export interface ClipRef {
  lane: string;                // laneKey
  clipId: number;
}

export function clipRefKey(r: ClipRef): string {
  return `${r.lane}/${r.clipId}`;
}

export function canAddClip(a: Arrangement, key: string): boolean {
  const lane = findLane(a, key);
  return !!lane && lane.clips.length < ARRANGEMENT_LIMITS.maxClipsPerLane;
}

/**
 * A new clip over [start, end), clamped into the free gap at `start`: Auto
 * on a switch lane, a flat curve at `value` on an automation lane. The
 * first clip of a project with no song end also sets the end, rounded up
 * to a whole bar, so the song is playable at once.
 */
export function addClip(
  a: Arrangement,
  key: string,
  start: number,
  end: number,
  value = 0.5
): { next: Arrangement; clipId: number | null } {
  const lane = findLane(a, key);
  if (!lane || !canAddClip(a, key)) return { next: a, clipId: null };
  const gap = gapAt(lane, start + EPS);
  if (!gap) return { next: a, clipId: null };
  const s = Math.max(gap.start, start);
  const e = Math.min(gap.end, end);
  if (e - s < EPS) return { next: a, clipId: null };

  const next = clone(a);
  const target = findLane(next, key)!;
  const id = mintId(next);
  const points =
    target.kind === "automation"
      ? [
          { offset: 0, value, tension: 0 },
          { offset: e - s, value, tension: 0 },
        ]
      : [];
  target.clips.push({ id, name: "", colour: target.colour, start: s, length: e - s, kind: "auto", port: 0, points });
  sortClips(target);
  if (next.songEnd <= 0) next.songEnd = barCeil(next, e);
  return { next, clipId: id };
}

/**
 * Drag clips' bodies by `delta` beats as one block: each keeps its length
 * and its spacing to the others. The block stops at beat 0 only, so it can
 * pass over other clips. The result may overlap: it is a preview until
 * landClips() cuts what ends up underneath.
 */
export function moveClips(a: Arrangement, refs: ClipRef[], delta: number): Arrangement {
  const moving = new Set(refs.map(clipRefKey));
  const isMoving = (lane: ArrangementLane, c: ArrangementClip) => moving.has(clipRefKey({ lane: laneKey(lane), clipId: c.id }));
  const starts = a.lanes.flatMap((lane) => lane.clips.filter((c) => isMoving(lane, c)).map((c) => c.start));
  if (starts.length === 0) return a;
  const d = Math.max(-Math.min(...starts), delta);
  if (Math.abs(d) < EPS) return a;

  const next = clone(a);
  for (const lane of next.lanes) {
    const moved = lane.clips.filter((c) => isMoving(lane, c));
    for (const c of moved) c.start += d;
    if (moved.length > 0) sortClips(lane);
  }
  return next;
}

/**
 * Drag one edge of a clip. The other edge stays put; the clip stops at
 * beat 0 and never gets shorter than `minLength`. It can run over its
 * neighbours: the result is a preview until landClips() cuts them. An
 * automation clip's curve stays where it was in the song: trimming cuts
 * it, with a point at the new edge so the shape inside is unchanged.
 */
export function resizeClip(a: Arrangement, key: string, clipId: number, edge: "start" | "end", beat: number, minLength: number): Arrangement {
  const lane = findLane(a, key);
  const clip = lane?.clips.find((c) => c.id === clipId);
  if (!lane || !clip) return a;
  const end = clipEnd(clip);
  const minLen = Math.min(minLength, clip.length);

  const next = clone(a);
  const target = findClip(next, key, clipId)!;
  if (edge === "start") {
    const s = Math.max(0, Math.min(end - minLen, beat));
    target.start = s;
    target.length = end - s;
  } else {
    const e = Math.max(clip.start + minLen, beat);
    target.length = e - clip.start;
  }
  if (lane.kind === "automation") target.points = reframePoints(clip.points, clip.start, target.start, target.length);
  return next;
}

function withClips(a: Arrangement, refs: ClipRef[], edit: (c: ArrangementClip, lane: ArrangementLane) => void): Arrangement {
  const next = clone(a);
  for (const r of refs) {
    const lane = findLane(next, r.lane);
    const c = lane?.clips.find((x) => x.id === r.clipId);
    if (lane && c) edit(c, lane);
  }
  return next;
}

/** Switch lanes only: a clip on an automation lane has a curve, not a value. */
export function setClipsValue(a: Arrangement, refs: ClipRef[], kind: ArrangementSegmentKind, port: number): Arrangement {
  return withClips(a, refs, (c, lane) => {
    if (lane.kind === "automation") return;
    c.kind = kind;
    c.port = kind === "input" ? port : 0;
  });
}

/** An automation clip's whole point list, replaced. Normalization sorts and clamps it. */
export function setClipPoints(a: Arrangement, ref: ClipRef, points: ArrangementAutomationPoint[]): Arrangement {
  return withClips(a, [ref], (c, lane) => {
    if (lane.kind === "automation") c.points = points.map((p) => ({ ...p }));
  });
}

export function renameClip(a: Arrangement, ref: ClipRef, name: string): Arrangement {
  return withClips(a, [ref], (c) => {
    c.name = name.trim();
  });
}

export function setClipsColour(a: Arrangement, refs: ClipRef[], colour: string): Arrangement {
  return withClips(a, refs, (c) => {
    c.colour = colour;
  });
}

export function deleteClips(a: Arrangement, refs: ClipRef[]): Arrangement {
  const next = clone(a);
  const doomed = new Set(refs.map(clipRefKey));
  for (const lane of next.lanes) lane.clips = lane.clips.filter((c) => !doomed.has(clipRefKey({ lane: laneKey(lane), clipId: c.id })));
  return next;
}

// --- copy, paste, duplicate ------------------------------------------------

/** Clips lifted out of the arrangement, each with its lane and its offset from the earliest one. */
export interface ClipClipboard {
  items: { lane: string; offset: number; clip: ArrangementClip }[];
  start: number;   // the earliest clip's start where it was copied, beats
  span: number;    // earliest start to latest end, beats
}

export function copyClips(a: Arrangement, refs: ClipRef[]): ClipClipboard | null {
  const found = refs.flatMap((r) => {
    const clip = findClip(a, r.lane, r.clipId);
    return clip ? [{ lane: r.lane, clip }] : [];
  });
  if (found.length === 0) return null;
  const start = Math.min(...found.map((f) => f.clip.start));
  const end = Math.max(...found.map((f) => clipEnd(f.clip)));
  return {
    items: found.map(({ lane, clip }) => ({
      lane,
      offset: clip.start - start,
      clip: { ...clip, points: clip.points.map((p) => ({ ...p })) },
    })),
    start,
    span: end - start,
  };
}

/**
 * Make room over [s, e) on a lane of `a`: clips inside go, a clip across
 * one edge is cut at it, a clip across both is split around the span. A
 * cut curve keeps its shape in place, same as resizeClip. `spared` clips
 * are left alone.
 */
function clearSpan(a: Arrangement, lane: ArrangementLane, s: number, e: number, spared?: (c: ArrangementClip) => boolean) {
  const automation = lane.kind === "automation";
  const kept: ArrangementClip[] = [];
  for (const c of lane.clips) {
    const end = clipEnd(c);
    if (end <= s + EPS || c.start >= e - EPS || spared?.(c)) {
      kept.push(c);
      continue;
    }
    const keepsLeft = c.start < s - EPS;
    if (keepsLeft) {
      kept.push({ ...c, length: s - c.start, points: automation ? reframePoints(c.points, c.start, c.start, s - c.start) : [] });
    }
    if (end > e + EPS) {
      kept.push({
        ...c,
        id: keepsLeft ? mintId(a) : c.id,
        start: e,
        length: end - e,
        points: automation ? reframePoints(c.points, c.start, e, end - e) : [],
      });
    }
  }
  lane.clips = kept;
}

/**
 * End of a move or resize: `after` is the preview, `refs` the dragged
 * clips. Whatever lies under them is cut away, same as a paste. Returns
 * `before` when nothing changed, or when a split would push a lane past
 * its clip limit, which cancels the whole drop.
 */
export function landClips(before: Arrangement, after: Arrangement, refs: ClipRef[]): Arrangement {
  if (after === before) return before;
  const landing = new Set(refs.map(clipRefKey));
  const next = clone(after);
  for (const lane of next.lanes) {
    const isLanding = (c: ArrangementClip) => landing.has(clipRefKey({ lane: laneKey(lane), clipId: c.id }));
    for (const c of lane.clips.filter(isLanding)) clearSpan(next, lane, c.start, clipEnd(c), isLanding);
    if (lane.clips.length > ARRANGEMENT_LIMITS.maxClipsPerLane) return before;
    sortClips(lane);
  }
  return next;
}

/**
 * Paste `board` with its earliest clip at `at`, each clip back on the lane
 * it came from. Overwrites: whatever lies under a pasted clip is cut away
 * first. A lane that is gone or full, or a clip past the song limit, is
 * skipped. Returns the pasted clips' refs.
 */
export function pasteClips(a: Arrangement, board: ClipClipboard, at: number): { next: Arrangement; pasted: ClipRef[] } {
  const next = clone(a);
  const pasted: ClipRef[] = [];
  const limit = maxSongBeats(a);
  for (const { lane: key, offset, clip } of board.items) {
    const lane = findLane(next, key);
    const s = Math.max(0, at + offset);
    const e = s + clip.length;
    if (!lane || e > limit + EPS) continue;
    const before = lane.clips;
    clearSpan(next, lane, s, e);
    if (lane.clips.length >= ARRANGEMENT_LIMITS.maxClipsPerLane) {
      lane.clips = before;
      continue;
    }
    const id = mintId(next);
    lane.clips.push({ ...clip, id, start: s, points: clip.points.map((p) => ({ ...p })) });
    sortClips(lane);
    pasted.push({ lane: key, clipId: id });
  }
  return { next, pasted };
}

/**
 * Ctrl+D: the selected clips as one block, copied right after the block's
 * own end, lanes and spacing kept. Overwrites what is there. Returns the
 * copies' refs.
 */
export function duplicateClips(a: Arrangement, refs: ClipRef[]): { next: Arrangement; copies: ClipRef[] } {
  const board = copyClips(a, refs);
  if (!board) return { next: a, copies: [] };
  const { next, pasted } = pasteClips(a, board, board.start + board.span);
  return { next, copies: pasted };
}

/** Shift+click: split a clip at `at`. Both halves keep its name, color and value; a curve is cut in two in place. */
export function splitClip(a: Arrangement, key: string, clipId: number, at: number): Arrangement {
  const clip = findClip(a, key, clipId);
  if (!clip || at <= clip.start + EPS || at >= clipEnd(clip) - EPS || !canAddClip(a, key)) return a;
  const next = clone(a);
  const lane = findLane(next, key)!;
  const left = lane.clips.find((c) => c.id === clipId)!;
  const id = mintId(next);
  const automation = lane.kind === "automation";
  lane.clips.push({
    ...left,
    id,
    start: at,
    length: clipEnd(left) - at,
    points: automation ? reframePoints(clip.points, clip.start, at, clipEnd(clip) - at) : [],
  });
  left.length = at - left.start;
  if (automation) left.points = reframePoints(clip.points, clip.start, clip.start, left.length);
  sortClips(lane);
  return next;
}

// --- markers -----------------------------------------------------------------

export function canAddMarker(a: Arrangement, start: number): boolean {
  return a.markers.length < ARRANGEMENT_LIMITS.maxMarkers && !a.markers.some((m) => Math.abs(m.start - start) < EPS);
}

export function addMarker(a: Arrangement, start: number): Arrangement {
  const s = Math.max(0, start);
  if (!canAddMarker(a, s)) return a;
  const next = clone(a);
  const id = mintId(next);
  next.markers.push({ id, name: `Marker ${next.markers.length + 1}`, colour: MARKER_COLOURS[next.markers.length % MARKER_COLOURS.length], start: s });
  next.markers.sort((x, y) => x.start - y.start);
  return next;
}

/** Drag a marker. Refused when another marker already sits at the target. */
export function moveMarker(a: Arrangement, id: number, start: number): Arrangement {
  const s = Math.max(0, start);
  if (a.markers.some((m) => m.id !== id && Math.abs(m.start - s) < EPS)) return a;
  const next = clone(a);
  const m = next.markers.find((x) => x.id === id);
  if (!m) return a;
  m.start = s;
  next.markers.sort((x, y) => x.start - y.start);
  return next;
}

export function renameMarker(a: Arrangement, id: number, name: string): Arrangement {
  const trimmed = name.trim();
  if (!trimmed) return a;
  const next = clone(a);
  const m = next.markers.find((x) => x.id === id);
  if (m) m.name = trimmed;
  return next;
}

export function setMarkerColour(a: Arrangement, id: number, colour: string): Arrangement {
  const next = clone(a);
  const m = next.markers.find((x) => x.id === id);
  if (m) m.colour = colour;
  return next;
}

export function deleteMarker(a: Arrangement, id: number): Arrangement {
  const next = clone(a);
  next.markers = next.markers.filter((m) => m.id !== id);
  return next;
}

// --- song, loop, lanes ---------------------------------------------------------

/** 0 clears the song end: no auto-stop, no lane following, Loop off. */
export function setSongEnd(a: Arrangement, beats: number): Arrangement {
  const next = clone(a);
  next.songEnd = Math.max(0, Math.min(maxSongBeats(a), beats));
  return next;
}

// --- tempo lane ------------------------------------------------------------------

export function clampBpm(bpm: number): number {
  return Math.max(ARRANGEMENT_LIMITS.minBpm, Math.min(ARRANGEMENT_LIMITS.maxBpm, bpm));
}

function sortTempoPoints(a: Arrangement) {
  a.tempoPoints.sort((x, y) => x.start - y.start);
}

// A tempo point means nothing without a song (the transport ignores the
// lane then): the first one gives the project a default song end, like
// the first clip does.
function ensureSong(a: Arrangement, reach: number) {
  if (a.songEnd > 0) return;
  a.songEnd = Math.max(beatOfBar(a, DEFAULT_SONG_BARS), barCeil(a, reach + EPS));
}

export function canAddTempoPoint(a: Arrangement, start: number): boolean {
  return (
    start > EPS &&
    a.tempoPoints.length < ARRANGEMENT_LIMITS.maxTempoPoints &&
    !a.tempoPoints.some((p) => Math.abs(p.start - start) < EPS)
  );
}

export function addTempoPoint(a: Arrangement, start: number, bpm: number, ramp = false): { next: Arrangement; id: number | null } {
  if (!canAddTempoPoint(a, start)) return { next: a, id: null };
  const next = clone(a);
  const id = mintId(next);
  next.tempoPoints.push({ id, start, bpm: clampBpm(bpm), ramp });
  sortTempoPoints(next);
  ensureSong(next, start);
  return { next, id };
}

/** Drag a point. Refused when another point already sits at the target. */
export function moveTempoPoint(a: Arrangement, id: number, start: number, bpm: number): Arrangement {
  const s = Math.max(1 / 64, start);
  if (a.tempoPoints.some((p) => p.id !== id && Math.abs(p.start - s) < EPS)) return a;
  const next = clone(a);
  const p = next.tempoPoints.find((x) => x.id === id);
  if (!p) return a;
  p.start = s;
  p.bpm = clampBpm(bpm);
  sortTempoPoints(next);
  return next;
}

export function setTempoPoint(a: Arrangement, id: number, edit: Partial<Pick<ArrangementTempoPoint, "bpm" | "ramp">>): Arrangement {
  const next = clone(a);
  const p = next.tempoPoints.find((x) => x.id === id);
  if (!p) return a;
  if (edit.bpm !== undefined) p.bpm = clampBpm(edit.bpm);
  if (edit.ramp !== undefined) p.ramp = edit.ramp;
  return next;
}

export function deleteTempoPoint(a: Arrangement, id: number): Arrangement {
  const next = clone(a);
  next.tempoPoints = next.tempoPoints.filter((p) => p.id !== id);
  return next;
}

/** Shows or hides the tempo lane. Hiding deletes its points, like removing a knob's lane. */
export function setTempoLaneShown(a: Arrangement, shown: boolean): Arrangement {
  const next = clone(a);
  next.tempoLaneShown = shown;
  if (!shown) next.tempoPoints = [];
  return next;
}

/** Shows or hides the time signature row. Hiding deletes its changes; bar 1's meter stays. */
export function setMeterRowShown(a: Arrangement, shown: boolean): Arrangement {
  const next = clone(a);
  next.meterRowShown = shown;
  if (!shown) next.meterChanges = [];
  return next;
}

// --- time signature ---------------------------------------------------------------

/** Bar 1's meter. */
export function setBaseMeter(a: Arrangement, numerator: number, denominator: number): Arrangement {
  const next = clone(a);
  next.beatsPerBar = clampNumerator(numerator);
  next.beatUnit = clampDenominator(denominator);
  return next;
}

/** A change at bar `bar` (0-based): replaces one already there; bar 0 sets bar 1's meter. */
export function setMeterAtBar(a: Arrangement, bar: number, numerator: number, denominator: number): Arrangement {
  if (bar <= 0) return setBaseMeter(a, numerator, denominator);
  const next = clone(a);
  const n = clampNumerator(numerator);
  const d = clampDenominator(denominator);
  const existing = next.meterChanges.find((m) => m.bar === bar);
  if (existing) {
    existing.numerator = n;
    existing.denominator = d;
  } else if (next.meterChanges.length < ARRANGEMENT_LIMITS.maxMeterChanges)
    next.meterChanges.push({ id: mintId(next), bar, numerator: n, denominator: d });
  else return a;
  next.meterChanges.sort((x, y) => x.bar - y.bar);
  return next;
}

/** Drag a change to another bar. Refused onto bar 1 or onto another change. */
export function moveMeterChange(a: Arrangement, id: number, bar: number): Arrangement {
  if (bar <= 0 || a.meterChanges.some((m) => m.id !== id && m.bar === bar)) return a;
  const next = clone(a);
  const m = next.meterChanges.find((x) => x.id === id);
  if (!m || m.bar === bar) return a;
  m.bar = bar;
  next.meterChanges.sort((x, y) => x.bar - y.bar);
  return next;
}

export function deleteMeterChange(a: Arrangement, id: number): Arrangement {
  const next = clone(a);
  next.meterChanges = next.meterChanges.filter((m: ArrangementMeterChange) => m.id !== id);
  return next;
}

export function setLoopRegion(a: Arrangement, start: number, end: number, enabled?: boolean): Arrangement {
  const next = clone(a);
  next.loopStart = Math.max(0, start);
  next.loopEnd = Math.max(next.loopStart, end);
  if (enabled !== undefined) next.loopEnabled = enabled;
  return next;
}

export function moveLane(a: Arrangement, from: number, to: number): Arrangement {
  if (from === to || from < 0 || from >= a.lanes.length) return a;
  const next = clone(a);
  const [lane] = next.lanes.splice(from, 1);
  next.lanes.splice(Math.max(0, Math.min(next.lanes.length, to)), 0, lane);
  return next;
}

// Mirrors arrangementLimits::minLaneHeightPx/maxLaneHeightPx.
export const LANE_MIN_HEIGHT = 18;
export const LANE_MAX_HEIGHT = 320;
export const SWITCH_LANE_HEIGHT = 26;       // .arrangement-timeline__row
export const AUTOMATION_LANE_HEIGHT = 56;   // the curve needs room
// An Audio Loop lane is a header row plus one row per track of the node.
// Its height and the resize handle are per track: every track row shares it.
export const AUDIO_LOOP_HEADER_HEIGHT = 26;
export const AUDIO_LOOP_TRACK_HEIGHT = 56;   // room for the waveform
// A Piano Roll lane is the same header row plus one note grid, its height
// the lane's own.
export const PIANO_ROLL_LANE_HEIGHT = 120;

export function laneDefaultHeight(lane: Pick<ArrangementLane, "kind">): number {
  if (lane.kind === "audioLoop") return AUDIO_LOOP_TRACK_HEIGHT;
  if (lane.kind === "pianoRoll") return PIANO_ROLL_LANE_HEIGHT;
  return lane.kind === "automation" ? AUTOMATION_LANE_HEIGHT : SWITCH_LANE_HEIGHT;
}

// The height a lane is drawn at: the minimum while collapsed, else its own.
export function laneHeight(lane: Pick<ArrangementLane, "kind" | "height" | "collapsed">): number {
  if (lane.collapsed) return LANE_MIN_HEIGHT;
  return lane.height > 0 ? lane.height : laneDefaultHeight(lane);
}

// The height a lane takes in the panel. An Audio Loop lane is its header
// plus `trackCount` rows of laneHeight(); a Piano Roll lane its header plus
// one grid; collapsed, the header alone.
export function laneDrawnHeight(lane: Pick<ArrangementLane, "kind" | "height" | "collapsed">, trackCount: number): number {
  if (lane.kind === "pianoRoll") return AUDIO_LOOP_HEADER_HEIGHT + (lane.collapsed ? 0 : laneHeight(lane));
  if (lane.kind !== "audioLoop") return laneHeight(lane);
  return AUDIO_LOOP_HEADER_HEIGHT + (lane.collapsed ? 0 : trackCount * laneHeight(lane));
}

// Setting a height expands a collapsed lane: dragging it open is the
// natural way out of the collapsed state.
export function setLaneHeight(a: Arrangement, key: string, height: number): Arrangement {
  const next = clone(a);
  const lane = findLane(next, key);
  if (!lane) return a;
  lane.height = Math.round(Math.max(LANE_MIN_HEIGHT, Math.min(LANE_MAX_HEIGHT, height)));
  lane.collapsed = false;
  return next;
}

export function setLaneCollapsed(a: Arrangement, key: string, collapsed: boolean): Arrangement {
  const next = clone(a);
  const lane = findLane(next, key);
  if (!lane) return a;
  lane.collapsed = collapsed;
  return next;
}

/**
 * Recolor a lane. Clips still on the lane's old color follow it; a clip
 * the user recolored on its own keeps its color.
 */
export function setLaneColour(a: Arrangement, key: string, colour: string): Arrangement {
  const next = clone(a);
  const lane = findLane(next, key);
  if (!lane) return a;
  for (const c of lane.clips) if (c.colour === lane.colour) c.colour = colour;
  lane.colour = colour;
  return next;
}

export function setSnap(a: Arrangement, snap: number): Arrangement {
  const next = clone(a);
  next.snap = snap;
  return next;
}

export function setLoopEnabled(a: Arrangement, enabled: boolean): Arrangement {
  const next = clone(a);
  next.loopEnabled = enabled;
  return next;
}
