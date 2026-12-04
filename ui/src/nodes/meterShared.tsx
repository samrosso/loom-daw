/**
 * Shared dB-meter math/ballistics and gauge rendering — used by MixerNode's
 * per-input/per-output meter, MeterNode (the standalone "advanced" peak+RMS
 * node), and OutputNode's own embedded meter. Previously duplicated
 * privately inside MixerNode.tsx; centralized here once a second and third
 * consumer needed the exact same levelToDb/meterColor logic rather than
 * three copies slowly drifting apart — same "shared once a second view
 * needs the same math" precedent nodes/pianoRollShared.tsx already set for
 * PianoRollNode/PianoRollEditor.
 *
 * Bigger/clearer per-channel meters pass: MixerNode.tsx's old flat
 * single-color CompactDbMeter (RMS fill + a thin peak-hold tick, no
 * gradation, no clip indication) was retired in favor of ChannelDbMeter
 * below — bigger, an in-track -12/-6/-3/0dB gradation, RMS and Peak drawn
 * as two overlapping color fills in the same track rather than a fill plus
 * a bare tick, and a dedicated clip LED. It's a plain, self-contained
 * component (a ChannelSource in, nothing Mixer-specific) precisely so
 * any other node needing a per-channel strip can reuse it the same way
 * MixerNode does for both its per-input rows and its own master-output
 * meter — see that file.
 */
import { memo, useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import type { LiveSource } from "@/live/useLive";
import type { PartRect } from "@/live/overlay/LiveOverlay";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, glow, noGlow, tokenColor } from "@/live/overlay/slotStyle";
import { Select } from "@/lib/Select";

/**
 * Why the ballistics, peak-hold and slow-readout helpers below are plain
 * closures, and why the meters paint onto the live overlay.
 *
 * They used to be hooks that advanced their state during render, which meant
 * every meter re-rendered on every ~30Hz tick (step 1b removed that). The
 * meters then wrote transforms and text onto DOM refs, which stopped the
 * renders but not the cost: every moving bar and digit invalidated its node's
 * raster tile, and with 98 nodes the GPU process spent its whole frame
 * rasterizing them (step 2's measurements). Now a meter keeps only its static
 * markup (tracks, graduation, labels) in the DOM and registers a slot with the
 * live overlay (live/overlay/LiveOverlay.ts), which paints the fills, hold
 * marks, clip LEDs and readout digits on one canvas.
 *
 * Every one of these values is a pure function of the previous value and the
 * new reading. Each helper keeps that state in its own closure and only steps
 * when the reading it is given differs from the last one, which makes a
 * repeated draw (a pan frame, a prop change) idempotent instead of
 * double-stepping a filter.
 */

// Lazily built once per component instance. useRef(makeState()) would
// allocate a throwaway object on every render.
export function useLazyRef<T extends object>(make: () => T): T {
  const ref = useRef<T | null>(null);
  if (ref.current === null) ref.current = make();
  return ref.current;
}
// -60..+3 dBFS is this app's own meter span. -60 is the conventional floor;
// +3 is deliberately NOT the conventional 0dBFS ceiling — it matches
// MixerProcessor::maxLevelDb, the Mixer's own Level fader headroom, so a
// channel driven at full boost has room to visibly register above 0dB on
// the bar instead of pinning to the exact same spot as unity. A signal can
// still momentarily exceed even that (a plugin/gain stage clipping well
// above 0dBFS is real, not hypothetical — see LevelEdge.tsx's own comment),
// so the numeric dB readouts below are still left uncapped past the
// ceiling; only the bar's own fill/gradation saturate at it, same as they
// already did at the floor.
export const METER_FLOOR_DB = -60;
export const METER_CEILING_DB = 3;

export function levelToDb(level: number): number {
  return level > 0 ? 20 * Math.log10(level) : METER_FLOOR_DB;
}

// A raw dB reading, clamped to the meter's own displayable floor — every
// caller below reads a level straight off the store (peak/rms, both
// theoretically unbounded above the ceiling) and wants a paintable value,
// not the literal dB number.
export function clampDb(db: number): number {
  return Math.max(METER_FLOOR_DB, db);
}

// Where a dB value falls along the meter's span, 0 (floor) to 1 (ceiling).
export function dbToPct(db: number): number {
  return Math.min(1, Math.max(0, (db - METER_FLOOR_DB) / (METER_CEILING_DB - METER_FLOOR_DB)));
}

export function meterColor(db: number): string {
  if (db >= -1) return tokenColor("red-400"); // at/near 0dBFS
  if (db >= -6) return tokenColor("amber-400"); // hot
  return tokenColor("emerald-400"); // normal: a status green, not the accent
}

// The graduation marks on AdvancedDbMeter's scale, ceiling-most first.
// METER_CEILING_DB itself is deliberately NOT in this list: +3 and 0 are
// only 3dB apart on a 63dB span, i.e. under 5% of the gauge's height —
// roughly 6px at the default 120px, which is less than one line of label
// text, so labelling both guaranteed they overlapped into an unreadable
// glyph pile at the top no matter how the two were anchored. The ceiling is
// instead conveyed by the gauge's own physical top edge, and 0dB — the mark
// that actually matters to read — gets the top of the ladder to itself.
export const METER_GRADUATION_DB = [0, -6, -12, -18, -24, -30, -36, -48, -60];

// Source/Graph/GraphTypes.h's kMeterScaleParamId — stepped index 0..3, in
// this exact order. Labels live here (frontend-only), not backend — the
// backend only ever carries the numeric index, same convention every other
// labeled stepped param in this codebase uses. Index 0 stays "-60" (the
// param default) so an existing project's saved index 0 is unaffected.
export const SCALE_OPTIONS = ["-60", "-90", "-48", "-36"] as const;
export type MeterScale = (typeof SCALE_OPTIONS)[number];

export function scaleFromIndex(index: number): MeterScale {
  return SCALE_OPTIONS[Math.round(index)] ?? SCALE_OPTIONS[0];
}

// Every "-N" scale changes the floor and graduation ladder only — the
// ceiling always stays at METER_CEILING_DB. -90 zooms the ladder out (more
// dB shown); -48 and -36 zoom it in on the top of the range (fewer dB, more
// resolution near 0dBFS, extra 3dB marks up top where they matter).
// Built once at module scope rather than per call. scaleConfig runs on every
// render of every meter, and a fresh object (and especially a fresh
// graduationDb array) each time would defeat DbGraduation's memo below — the
// ladder would be rebuilt on every render to draw the identical twelve labels.
const SCALE_CONFIGS: Record<MeterScale, { floorDb: number; ceilingDb: number; graduationDb: number[] }> = {
  "-90": {
    floorDb: -90,
    ceilingDb: METER_CEILING_DB,
    graduationDb: [0, -6, -12, -18, -24, -30, -36, -48, -60, -72, -84, -90],
  },
  "-48": {
    floorDb: -48,
    ceilingDb: METER_CEILING_DB,
    graduationDb: [0, -3, -6, -12, -18, -24, -30, -36, -42, -48],
  },
  "-36": {
    floorDb: -36,
    ceilingDb: METER_CEILING_DB,
    graduationDb: [0, -3, -6, -9, -12, -18, -24, -30, -36],
  },
  "-60": { floorDb: METER_FLOOR_DB, ceilingDb: METER_CEILING_DB, graduationDb: METER_GRADUATION_DB },
};

export function scaleConfig(scale: MeterScale): { floorDb: number; ceilingDb: number; graduationDb: number[] } {
  // "-60" doubles as the fallback for any unrecognized value.
  return SCALE_CONFIGS[scale] ?? SCALE_CONFIGS["-60"];
}

// Source/Graph/GraphTypes.h's kMeterBallisticsParamId — stepped index 0..2.
// Reshapes the PEAK gauge only (RMS keeps its own fixed ~300ms EMA in every
// mode — see the design spec's own "Ballistics reshapes the peak gauge
// only" paragraph). Purely frontend: all three modes are re-shapings of a
// value the backend already publishes at 30Hz, no backend support needed.
export const BALLISTICS_OPTIONS = ["Digital", "VU", "PPM"] as const;
export type MeterBallistics = (typeof BALLISTICS_OPTIONS)[number];

export function ballisticsFromIndex(index: number): MeterBallistics {
  return BALLISTICS_OPTIONS[Math.round(index)] ?? BALLISTICS_OPTIONS[0];
}

// Source/Graph/GraphTypes.h's kMeterScopeQualityParamId/
// kMeterSpectrumQualityParamId - both the same stepped index 0..1, Low/
// High, sharing this one Low/High vocabulary rather than each declaring its
// own duplicate pair (unlike Scale/Ballistics/SpectrumSlope above, which
// are each meaningfully different lists).
// Source/Graph/GraphTypes.h's kMeterChannelModeParamId, stepped 0..1.
export const CHANNEL_MODE_OPTIONS = ["Stereo", "Mid/Side"] as const;
export type MeterChannelMode = (typeof CHANNEL_MODE_OPTIONS)[number];

export function channelModeFromIndex(index: number): MeterChannelMode {
  return CHANNEL_MODE_OPTIONS[Math.round(index)] ?? CHANNEL_MODE_OPTIONS[0];
}

export const QUALITY_OPTIONS = ["Low", "High"] as const;
export type MeterQuality = (typeof QUALITY_OPTIONS)[number];

export function qualityFromIndex(index: number): MeterQuality {
  return QUALITY_OPTIONS[Math.round(index)] ?? QUALITY_OPTIONS[0];
}

// Peak-hold: snaps up instantly to a new, higher peak; holds there for
// `holdMs`; then falls at `fallDbPerSec` until the next peak or the floor.
// A frontend-only embellishment layered on top of the backend's own peak
// ballistics (LevelTapProcessor's ~300ms release) — that release already
// makes the underlying peak *value* feel alive, but a real console/plugin
// meter also shows a thin held marker that lingers noticeably longer than
// the bar itself, so a brief transient stays legible instead of flashing by
// in a single frame. Driven entirely by the ~30Hz meter tick: it steps only
// when the dB it is given changes.
export function createPeakHold(holdMs = 1200, fallDbPerSec = 30): (db: number) => number {
  const s = { lastDb: Number.NaN, held: Number.NaN, heldAt: 0, at: 0 };

  return (db) => {
    const now = performance.now();
    if (Number.isNaN(s.held)) {
      s.held = db;
      s.heldAt = now;
      s.at = now;
    }
    if (db !== s.lastDb) {
      const dt = (now - s.at) / 1000;
      s.at = now;
      s.lastDb = db;

      if (db >= s.held) {
        s.held = db;
        s.heldAt = now;
      } else if (now - s.heldAt > holdMs) {
        s.held = Math.max(db, s.held - fallDbPerSec * dt);
      }
    }
    return s.held;
  };
}

// Slows a numeric readout down to something legible. The gauges stay live at
// the ~30Hz push rate, but the digits below them change at most every
// `intervalMs` (~4x/sec by default) — fast enough to feel live, slow enough
// to actually read. mode "max" reports the loudest value seen during each
// interval (so a transient between two emits is still caught); mode "latest"
// just samples the value at the emit. Steps only when the dB it is given
// changes, no timer of its own.
export function createSlowReadout(mode: "max" | "latest", intervalMs = 250): (db: number) => number {
  const s = { lastDb: Number.NaN, accum: Number.NaN, shown: Number.NaN, lastEmit: 0 };

  return (db) => {
    if (Number.isNaN(s.shown)) {
      s.accum = db;
      s.shown = db;
      s.lastEmit = performance.now();
    }
    if (db !== s.lastDb) {
      s.lastDb = db;
      s.accum = mode === "max" ? Math.max(s.accum, db) : db;

      const now = performance.now();
      if (now - s.lastEmit >= intervalMs) {
        s.lastEmit = now;
        s.shown = s.accum;
        s.accum = db;
      }
    }
    return s.shown;
  };
}

/** What a live meter draws, read straight off the live store each frame. */
export interface LevelReading {
  peakLeft: number;
  peakRight: number;
  // The gauge level after Ballistics, when the source computes one (the
  // Meter node's MeterProcessor). Without it the gauge shows the peak.
  levelLeft?: number;
  levelRight?: number;
  rmsLeft: number;
  rmsRight: number;
  truePeakLeft: number;
  truePeakRight: number;
  clipCount: number;
}

/**
 * Where a meter's readings come from: the live keys to watch, and a function
 * that fills `out` with the current values. Built by the node that owns the
 * meter, so the meter itself stays source-agnostic. Cheap to rebuild every
 * render: only the content of `subs` decides what is subscribed.
 */
export interface LevelSource {
  subs: readonly LiveSource[];
  read(out: LevelReading): void;
}

/** The Meter node's own MeterProcessor reading, keyed by node id. */
export function meterNodeSource(nodeId: number): LevelSource {
  return {
    subs: [{ channel: "meterNodeState", key: nodeId }],
    read(out) {
      const m = liveStore.get("meterNodeState", nodeId);
      out.peakLeft = m?.peakLeft ?? 0;
      out.peakRight = m?.peakRight ?? 0;
      out.levelLeft = m?.levelLeft ?? 0;
      out.levelRight = m?.levelRight ?? 0;
      out.rmsLeft = m?.rmsLeft ?? 0;
      out.rmsRight = m?.rmsRight ?? 0;
      out.truePeakLeft = m?.truePeakLeft ?? 0;
      out.truePeakRight = m?.truePeakRight ?? 0;
      out.clipCount = m?.clipCount ?? 0;
    },
  };
}

/** The level tap on one edge (the Output node's meter), keyed by edge id. */
export function edgeLevelSource(edgeId: number | undefined): LevelSource {
  const subs: LiveSource[] =
    edgeId === undefined
      ? []
      : [
          { channel: "edgePeakLeft", key: edgeId },
          { channel: "edgePeakRight", key: edgeId },
          { channel: "edgeRmsLeft", key: edgeId },
          { channel: "edgeRmsRight", key: edgeId },
          { channel: "edgeTruePeakLeft", key: edgeId },
          { channel: "edgeTruePeakRight", key: edgeId },
          { channel: "edgeClipCounts", key: edgeId },
        ];
  return {
    subs,
    read(out) {
      out.peakLeft = edgeId === undefined ? 0 : (liveStore.get("edgePeakLeft", edgeId) ?? 0);
      out.peakRight = edgeId === undefined ? 0 : (liveStore.get("edgePeakRight", edgeId) ?? 0);
      out.rmsLeft = edgeId === undefined ? 0 : (liveStore.get("edgeRmsLeft", edgeId) ?? 0);
      out.rmsRight = edgeId === undefined ? 0 : (liveStore.get("edgeRmsRight", edgeId) ?? 0);
      out.truePeakLeft = edgeId === undefined ? 0 : (liveStore.get("edgeTruePeakLeft", edgeId) ?? 0);
      out.truePeakRight = edgeId === undefined ? 0 : (liveStore.get("edgeTruePeakRight", edgeId) ?? 0);
      out.clipCount = edgeId === undefined ? 0 : (liveStore.get("edgeClipCounts", edgeId) ?? 0);
    },
  };
}

/** A single-channel peak and RMS pair, for ChannelDbMeter. */
export interface ChannelReading {
  peak: number;
  rms: number;
}

export interface ChannelSource {
  subs: readonly LiveSource[];
  read(out: ChannelReading): void;
}

/** The peak and RMS level taps on one edge (Mixer strips, BandSplitter bands). */
export function edgeChannelSource(edgeId: number | undefined): ChannelSource {
  return {
    subs:
      edgeId === undefined
        ? []
        : [
            { channel: "edgeLevels", key: edgeId },
            { channel: "edgeRmsLevels", key: edgeId },
          ],
    read(out) {
      out.peak = edgeId === undefined ? 0 : (liveStore.get("edgeLevels", edgeId) ?? 0);
      out.rms = edgeId === undefined ? 0 : (liveStore.get("edgeRmsLevels", edgeId) ?? 0);
    },
  };
}

/** The peakLevel/rmsLevel fields of a recorder, resampler or hardware input's live state. */
export function nodeStateChannelSource(
  channel: "recorderStates" | "resamplerStates" | "hardwareInputStates",
  nodeId: number,
): ChannelSource {
  return {
    subs: [{ channel, key: nodeId }],
    read(out) {
      const s = liveStore.get(channel, nodeId);
      out.peak = s?.peakLevel ?? 0;
      out.rms = s?.rmsLevel ?? 0;
    },
  };
}
// The dB points drawn as vertical gradation lines directly inside a
// ChannelDbMeter's own track — a different, sparser set than
// METER_GRADUATION_DB's fuller text-label ladder above (AdvancedDbMeter's
// own separate label column): these are meant as quick in-track reference
// lines on a much smaller per-channel strip, not a full scale, so only a
// couple of points are drawn. 0dB is drawn brighter/thicker than the others
// so it still reads as the nominal/unity reference even though it's no
// longer the track's own physical right edge — METER_CEILING_DB is.
const CHANNEL_METER_GRADUATION_DB = [-12, 0];

/**
 * The bigger, clearer per-channel meter — see this file's own top comment.
 * RMS (a musical, less flickery reading than raw peak) fills the track in
 * its own threshold-colored fill; Peak overlays a second, fixed-color
 * translucent fill on top, reaching further right whenever the signal has
 * any transient headroom above its own RMS average (which is almost
 * always) — that's what makes the two readings visually distinct "two
 * colors overlapping" rather than one fill at two different brightnesses.
 * A thin bright peak-hold tick (see createPeakHold) rides on top of both.
 * The clip LED lights on the SAME held-peak value the tick uses, not the
 * instantaneous peak, so a brief single-block overshoot still stays
 * legible for a moment instead of flashing on for one frame. The track
 * itself has no LED sharing its row (unlike the older CompactDbMeter this
 * replaced), so it spans the FULL width of the component; the LED instead
 * sits in a second row below the track, to the left of the held-peak dB
 * readout it corresponds to, both left-aligned under the track's own left
 * edge — a clip indicator reads naturally right next to the number it's
 * flagging, and left-aligning (rather than centering) keeps that pairing
 * anchored to a fixed spot instead of drifting with the text's own width.
 *
 * The DOM is only the track box, the LED's box and the readout's box. The
 * fills, the in-track graduation lines (which sit ABOVE the fills, so they
 * are painted with them), the hold tick, the LED and the digits are one
 * overlay slot.
 */
export function ChannelDbMeter({
  source,
  gain = 1,
  disabledTitle,
  className = "",
}: {
  source: ChannelSource;
  // Linear gain applied to the raw reading before it is drawn (Mixer strips
  // scale the pre-fader edge tap by the channel's own Level and Mute).
  gain?: number;
  // Set (to e.g. "No input connected") when there's no live edge to read —
  // shown as the tooltip in place of the live dB readout.
  disabledTitle?: string;
  className?: string;
}) {
  const trackRef = useRef<HTMLDivElement>(null);
  const ledRef = useRef<HTMLDivElement>(null);
  const valueRef = useRef<HTMLSpanElement>(null);
  const s = useLazyRef(() => ({
    holdPeak: createPeakHold(),
    reading: { peak: 0, rms: 0 } as ChannelReading,
    peakDb: METER_FLOOR_DB,
    rmsDb: METER_FLOOR_DB,
    heldDb: METER_FLOOR_DB,
  }));

  const { invalidate } = useLiveSlot({
    kind: "meter.channel",
    sources: source.subs,
    parts: () => [trackRef.current, ledRef.current, valueRef.current],
    bleed: 8,
    draw(ctx, [track, led, value]) {
      source.read(s.reading);
      const peakDb = clampDb(levelToDb(s.reading.peak * gain));
      const rmsDb = clampDb(levelToDb(s.reading.rms * gain));
      const heldPeakDb = s.holdPeak(peakDb);
      s.peakDb = peakDb;
      s.rmsDb = rmsDb;
      s.heldDb = heldPeakDb;

      if (track.w > 0) {
        // No clip: the DOM track clipped these to its box (and 0.8px corners), so the
        // lines that run past the right edge are cut to it here by hand.
        const right = track.x + track.w;
        ctx.fillStyle = meterColor(rmsDb);
        ctx.fillRect(track.x, track.y, track.w * dbToPct(rmsDb), track.h);
        ctx.fillStyle = tokenColor("sky-300", 0.35);
        ctx.fillRect(track.x, track.y, track.w * dbToPct(peakDb), track.h);
        for (const db of CHANNEL_METER_GRADUATION_DB) {
          const left = Math.max(track.x, track.x + dbToPct(db) * track.w - 1);
          const width = Math.min(db === 0 ? track.w * 0.1 : 50, right - left);
          ctx.fillStyle = db === 0 ? tokenColor("red-900", 0.7) : tokenColor("neutral-50", 0.1);
          if (width > 0) ctx.fillRect(left, track.y, width, track.h);
        }
        ctx.fillStyle = tokenColor("neutral-50");
        ctx.fillRect(Math.max(track.x, track.x + dbToPct(heldPeakDb) * track.w - 1), track.y, 1, track.h);
      }

      if (led.w > 0) {
        const cx = led.x + led.w / 2;
        const cy = led.y + led.h / 2;
        const r = led.w / 2;
        if (heldPeakDb >= 0) {
          ctx.fillStyle = tokenColor("red-500");
          glow(ctx, "rgba(239, 68, 68, 0.85)", 5);
          ctx.beginPath();
          ctx.arc(cx, cy, r + 2, 0, Math.PI * 2);
          ctx.fill();
          noGlow(ctx);
          ctx.beginPath();
          ctx.arc(cx, cy, r, 0, Math.PI * 2);
          ctx.fill();
        } else {
          ctx.fillStyle = tokenColor("neutral-900");
          ctx.beginPath();
          ctx.arc(cx, cy, r + 1, 0, Math.PI * 2);
          ctx.fill();
          ctx.fillStyle = tokenColor("neutral-700");
          ctx.beginPath();
          ctx.arc(cx, cy, r, 0, Math.PI * 2);
          ctx.fill();
        }
      }
      drawTextIn(ctx, value, `${heldPeakDb.toFixed(1)} dB`);
    },
    debug: () => ({ peakDb: s.peakDb, rmsDb: s.rmsDb, heldDb: s.heldDb }),
  });
  // The reading itself arrives through the live subscription; a changed gain
  // needs the same draw once, right away.
  useLayoutEffect(() => {
    invalidate();
  }, [gain, invalidate]);

  // The tooltip shows the live reading, written once when the pointer arrives
  // rather than on every tick (a title write per tick would be a DOM mutation).
  const refreshTitle = (el: HTMLDivElement) => {
    source.read(s.reading);
    const peakDb = clampDb(levelToDb(s.reading.peak * gain));
    const rmsDb = clampDb(levelToDb(s.reading.rms * gain));
    el.title = disabledTitle ?? `${peakDb.toFixed(1)} dB (RMS ${rmsDb.toFixed(1)} dB)`;
  };

  return (
    <div className={`channel-db-meter ${className}`}>
      <div
        ref={trackRef}
        className="channel-db-meter__track"
        title={disabledTitle}
        onPointerEnter={(e) => refreshTitle(e.currentTarget)}
      />
      <div className="channel-db-meter__footer">
        <div ref={ledRef} className="channel-db-meter__clip-led" title="Clip indicator, lights above 0 dBFS" />
        <span ref={valueRef} className="channel-db-meter__held-value" title="Held peak level reached" />
      </div>
    </div>
  );
}
// The draggable Target reference line (kMeterTargetParamId) — a horizontal
// marker inside the gauge column, vertical-drag-to-adjust like every other
// value-drag gesture in this app (Knob.tsx's own vertical-drag convention),
// but a direct 1:1 position mapping (drag position IS the target dB), not a
// relative delta — dragging a physical line on a physical scale is a
// position gesture, not a rate gesture.
//
// Two elements: a full-height, click-through layer that exists only as the
// coordinate reference the drag math measures against, and a thin ~12px
// handle band straddling the line that is the sole thing taking pointer
// events. The old version made the whole gauge area an ns-resize hitbox and
// drew the line as a bold full-width dash; this keeps the gesture local to
// the line and renders it as a 1px rule with a small dB tag at the left.
function TargetLine({
  db,
  floorDb,
  ceilingDb,
  onChange,
  onCommit,
}: {
  db: number;
  floorDb: number;
  ceilingDb: number;
  onChange: (db: number) => void;
  onCommit: (db: number) => void;
}) {
  const layerRef = useRef<HTMLDivElement>(null);
  const draggingRef = useRef(false);

  function dbFromClientY(clientY: number): number {
    const rect = layerRef.current?.getBoundingClientRect();
    if (!rect || rect.height === 0) return db;
    const fraction = 1 - (clientY - rect.top) / rect.height;
    const clamped = Math.min(1, Math.max(0, fraction));
    return floorDb + clamped * (ceilingDb - floorDb);
  }

  const pct = ceilingDb > floorDb ? Math.min(1, Math.max(0, (db - floorDb) / (ceilingDb - floorDb))) : 0;

  return (
    <div ref={layerRef} className="advanced-db-meter__target-layer">
      <div
        className="nodrag advanced-db-meter__target-handle"
        style={{ bottom: `${pct * 100}%` }}
        title={`Target ${db.toFixed(1)} dB`}
        onPointerDown={(e) => {
          if (e.button !== 0) return;
          e.currentTarget.setPointerCapture(e.pointerId);
          draggingRef.current = true;
          onChange(dbFromClientY(e.clientY));
        }}
        onPointerMove={(e) => {
          if (!draggingRef.current) return;
          onChange(dbFromClientY(e.clientY));
        }}
        onPointerUp={(e) => {
          if (!draggingRef.current) return;
          e.currentTarget.releasePointerCapture(e.pointerId);
          draggingRef.current = false;
          onCommit(dbFromClientY(e.clientY));
        }}
        // A cancelled drag still commits where it last was, so the live
        // value it previewed is not left out of undo and save.
        onPointerCancel={() => {
          if (!draggingRef.current) return;
          draggingRef.current = false;
          onCommit(db);
        }}
      >
        <span className="advanced-db-meter__target-tag">{Math.round(db)}</span>
      </div>
    </div>
  );
}

const GRADUATION_WIDTH_PX = 26;

// Two overlapping fills in one gauge column: RMS (threshold-colored, the
// musical reading) underneath, Peak (a fixed translucent overlay) on top —
// the same "two colors overlapping, not one fill at two brightnesses"
// pattern ChannelDbMeter already established, just per-channel here instead
// of collapsed to one worst-channel figure. A bright peak-hold tick rides on
// top of both, same createPeakHold this file already exports.
//
// Width is CSS-driven (.advanced-db-meter__gauge, styles/nodes.css), not a
// fixed inline pixel value like the old GAUGE_WIDTH_PX constant here used to
// be — that fixed width was the bug: the two bars stayed a constant 18px
// wide and simply sat centered in whatever extra space a resized node's
// gauges area had, instead of the bars themselves growing with the node.
const GaugeBar = memo(function GaugeBar({ gaugeRef }: { gaugeRef: React.Ref<HTMLDivElement> }) {
  return <div ref={gaugeRef} className="advanced-db-meter__gauge" />;
});
// Memoized: its three props only ever change when the user picks a different
// Scale, so a re-render of the meter (a callback prop changing, say) does not
// rebuild and re-reconcile a dozen label/tick pairs to produce the exact same
// ladder. scaleConfig above returns a stable object per scale precisely so
// this comparison can succeed.
const DbGraduation = memo(function DbGraduation({
  floorDb,
  ceilingDb,
  graduationDb,
}: {
  floorDb: number;
  ceilingDb: number;
  graduationDb: number[];
}) {
  const minDb = graduationDb[graduationDb.length - 1] ?? floorDb;
  const pct = (db: number) => (ceilingDb > floorDb ? Math.min(1, Math.max(0, (db - floorDb) / (ceilingDb - floorDb))) : 0);

  return (
    <div className="advanced-db-meter__graduation" style={{ width: GRADUATION_WIDTH_PX }}>
      {graduationDb.map((db) => {
        const flushBottom = db === minDb;
        return (
          <div
            key={db}
            className={`advanced-db-meter__graduation-mark${
              flushBottom ? " advanced-db-meter__graduation-mark--bottom" : ""
            }${db === 0 ? " advanced-db-meter__graduation-mark--zero" : ""}`}
            style={flushBottom ? undefined : { bottom: `${pct(db) * 100}%` }}
          >
            <span className="advanced-db-meter__graduation-text">{db}</span>
            <span className="advanced-db-meter__graduation-tick" />
          </div>
        );
      })}
    </div>
  );
});

// The "advanced" meter — now L/R split (see this file's own top comment for
// why: today's RMS/Peak split becomes L/R, each carrying RMS as a fill with
// Peak overlaid, which is the console-standard layout and strictly more
// informative than a merged worst-channel figure). Source-agnostic: takes a
// LevelSource in, no knowledge of whether the caller is MeterNode.tsx
// (the MeterProcessor's own reading) or OutputNode.tsx (the level tap on the
// edge feeding it) — see the design spec's own "Data flow" diagram.
//
// The gauges and footer digits are drawn imperatively (see this file's top
// comment): the component renders once and again only when scale, ballistics,
// target or a callback changes.
/**
 * The Level view's running state: peak holds, slow readouts, the
 * max-peak latch and the clip baseline. A plain object so it can outlive the
 * view: the Meter node keeps one per node in its session (meter/meterSession.ts)
 * and steps it on every push, so a tab switch no longer wipes max and clip.
 * The Output node, which has no session, keeps its own per component.
 */
export function createAdvancedMeterState() {
  return {
    reading: {
      peakLeft: 0,
      peakRight: 0,
      rmsLeft: 0,
      rmsRight: 0,
      truePeakLeft: 0,
      truePeakRight: 0,
      clipCount: 0,
    } as LevelReading,
    holdLeft: createPeakHold(),
    holdRight: createPeakHold(),
    shown: [
      createSlowReadout("max"),
      createSlowReadout("max"),
      createSlowReadout("latest"),
      createSlowReadout("latest"),
      createSlowReadout("max"),
      createSlowReadout("max"),
    ],
    // Max-peak latch: frontend-only, safe because peak release is ~300ms
    // (spans ~9 frames at 30Hz), so a transient can't slip between two
    // pushes — see the design spec's own "max-peak latch" paragraph.
    maxPeakDb: -Infinity,
    peakForLatch: -Infinity,
    // Clip count is the pushed monotonic counter minus a baseline latched at
    // the first reading — the reset button needs no bridge call. Clamped at 0
    // in case the backend counter is ever reset independently (e.g. an audio
    // device reconfigure) while a baseline from before that reset is latched.
    clipBaseline: null as number | null,
    // The latest stepped state: levels for the gauges, strings for the digits.
    cur: { peakLeftDb: METER_FLOOR_DB, peakRightDb: METER_FLOOR_DB, rmsLeftDb: METER_FLOOR_DB, rmsRightDb: METER_FLOOR_DB, heldLeftDb: METER_FLOOR_DB, heldRightDb: METER_FLOOR_DB },
    text: [] as string[],
    // What the last step showed, for the debug API.
    lastDraw: { peakLeftDb: METER_FLOOR_DB, rmsLeftDb: METER_FLOOR_DB, footer0: "" },
  };
}
export type AdvancedMeterState = ReturnType<typeof createAdvancedMeterState>;

// Reads the source and advances every filter, hold and latch to it. Both slots
// below call it, and it is idempotent: each helper steps only when the reading it
// is given has changed, so whichever slot runs first does the work.
export function stepAdvancedMeter(s: AdvancedMeterState, source: LevelSource): void {
  const r = s.reading;
  source.read(r);
  const rawPeakLeftDb = clampDb(levelToDb(r.peakLeft));
  const rawPeakRightDb = clampDb(levelToDb(r.peakRight));
  // The gauge: the source's ballistic level (MeterProcessor integrates VU
  // and PPM per sample), else the peak itself.
  const peakLeftDb = r.levelLeft === undefined ? rawPeakLeftDb : clampDb(levelToDb(r.levelLeft));
  const peakRightDb = r.levelRight === undefined ? rawPeakRightDb : clampDb(levelToDb(r.levelRight));
  const rmsLeftDb = clampDb(levelToDb(r.rmsLeft));
  const rmsRightDb = clampDb(levelToDb(r.rmsRight));
  const truePeakLeftDb = clampDb(levelToDb(r.truePeakLeft));
  const truePeakRightDb = clampDb(levelToDb(r.truePeakRight));
  const heldLeftDb = s.holdLeft(peakLeftDb);
  const heldRightDb = s.holdRight(peakRightDb);

  s.peakForLatch = Math.max(rawPeakLeftDb, rawPeakRightDb);
  if (s.peakForLatch > s.maxPeakDb) s.maxPeakDb = s.peakForLatch;
  s.clipBaseline ??= r.clipCount;

  // Peak and true peak report each interval's max so a transient still shows;
  // rms samples the latest. The PEAK digits are the sample peak, whatever
  // the gauge's ballistics.
  s.text = [
    s.shown[0](rawPeakLeftDb).toFixed(1),
    s.shown[1](rawPeakRightDb).toFixed(1),
    s.shown[2](rmsLeftDb).toFixed(1),
    s.shown[3](rmsRightDb).toFixed(1),
    s.shown[4](truePeakLeftDb).toFixed(1),
    s.shown[5](truePeakRightDb).toFixed(1),
    s.maxPeakDb.toFixed(1),
    String(Math.max(0, r.clipCount - s.clipBaseline)),
  ];
  s.cur = { peakLeftDb, peakRightDb, rmsLeftDb, rmsRightDb, heldLeftDb, heldRightDb };
  s.lastDraw = { peakLeftDb, rmsLeftDb, footer0: s.text[0] };
}

/** The reset button: max restarts from the current peak, clip from the current count. */
export function resetAdvancedMeterPeakAndClip(s: AdvancedMeterState): void {
  s.maxPeakDb = s.peakForLatch;
  s.clipBaseline = s.reading.clipCount;
}

export function AdvancedDbMeter({
  source,
  scale,
  ballistics,
  targetDb,
  onScaleChange,
  onBallisticsChange,
  onTargetChange,
  onTargetCommit,
  compact = false,
  state,
  channelLabels = ["L", "R"],
  channelMode,
  onChannelModeChange,
}: {
  source: LevelSource;
  scale: MeterScale;
  // Only shown in its select: the gauge's ballistics come from the source.
  ballistics?: MeterBallistics;
  // Optional: the draggable Target reference line is a Meter-node feature.
  // OutputNode.tsx omits all three, so no line renders there at all.
  targetDb?: number;
  // Optional: the Scale/Ballistics selects render only when both are given.
  onScaleChange?: (scale: MeterScale) => void;
  onBallisticsChange?: (ballistics: MeterBallistics) => void;
  onTargetChange?: (db: number) => void;
  onTargetCommit?: (db: number) => void;
  // Compact drops the peak/rms/true readout rows, keeping only MAX and CLIP.
  compact?: boolean;
  // Running state kept outside the component (the Meter node's session).
  // Omitted: the component keeps its own, lost on unmount.
  state?: AdvancedMeterState;
  // The gauges' names: L/R, or M/S when the source meters Mid/Side.
  channelLabels?: readonly [string, string];
  // The Meter's Channels select (Stereo or Mid/Side), shown when given.
  channelMode?: MeterChannelMode;
  onChannelModeChange?: (mode: MeterChannelMode) => void;
}) {
  const { floorDb, ceilingDb, graduationDb } = scaleConfig(scale);

  const leftGauge = useRef<HTMLDivElement>(null);
  const rightGauge = useRef<HTMLDivElement>(null);
  const gaugesRef = useRef<HTMLDivElement>(null);
  // peak L/R, rms L/R, true L/R, MAX, CLIP.
  const footerRefs = useRef<Array<HTMLSpanElement | null>>([]);

  const own = useLazyRef(createAdvancedMeterState);
  const s = state ?? own;
  // What this mount last painted. Per mount, not in the shared state: a
  // remounted view must paint its digits once even if they did not change.
  const drawn = useLazyRef(() => ({ text: "" }));
  const step = () => stepAdvancedMeter(s, source);

  // The gauges and the Target rule change at the push rate.
  const { invalidate: invalidateGauges } = useLiveSlot({
    kind: "meter.advanced",
    sources: source.subs,
    // Both gauges, then the gauges' own area (the Target rule spans it).
    parts: () => [leftGauge.current, rightGauge.current, gaugesRef.current],
    draw(ctx, parts) {
      step();
      const c = s.cur;
      const pct = (db: number) => (ceilingDb > floorDb ? Math.min(1, Math.max(0, (db - floorDb) / (ceilingDb - floorDb))) : 0);
      const peakFill = tokenColor("sky-300", 0.35);
      // No clip: every fill stays inside its gauge's box (the DOM's 0.8px corner
      // rounding is dropped, as it costs a clip path per gauge per frame).
      const drawGauge = (g: PartRect, rmsDb: number, peakDb: number, heldPeakDb: number) => {
        if (g.w <= 0) return;
        const rmsH = g.h * pct(rmsDb);
        ctx.fillStyle = meterColor(rmsDb);
        ctx.fillRect(g.x, g.y + g.h - rmsH, g.w, rmsH);
        const peakH = g.h * pct(peakDb);
        ctx.fillStyle = peakFill;
        ctx.fillRect(g.x, g.y + g.h - peakH, g.w, peakH);
        // The 2px hold mark rides its own height above the gauge's bottom.
        ctx.fillStyle = "rgb(255 255 255 / 0.9)";
        ctx.fillRect(g.x, g.y + g.h - g.h * pct(heldPeakDb) - 2, g.w, 2);
      };
      drawGauge(parts[0], c.rmsLeftDb, c.peakLeftDb, c.heldLeftDb);
      drawGauge(parts[1], c.rmsRightDb, c.peakRightDb, c.heldRightDb);

      // The Target line crosses the gauges, so it has to be painted after the
      // fills it sits above in the DOM.
      const area = parts[2];
      if (targetDb !== undefined && area.w > 0) {
        ctx.fillStyle = tokenColor("amber-400", 0.5);
        ctx.fillRect(area.x, area.y + area.h * (1 - pct(targetDb)), area.w, 1);
      }
    },
    debug: () => s.lastDraw,
  });
  // The eight footer readouts change a few times a second (the slow readouts hold
  // for 250ms) while the source ticks at 30Hz, so this slot only redraws when a
  // string actually differs: the digits are the most expensive thing on the meter.
  const { invalidate: invalidateDigits } = useLiveSlot({
    kind: "meter.advanced.digits",
    sources: source.subs,
    // Compact mode never mounts readouts 0-5; their holes must read as null.
    parts: () => Array.from({ length: 8 }, (_, i) => footerRefs.current[i] ?? null),
    shouldDraw() {
      step();
      return s.text.join("|") !== drawn.text;
    },
    draw(ctx, parts) {
      step();
      for (let i = 0; i < 8; i++) drawTextIn(ctx, parts[i], s.text[i]);
      drawn.text = s.text.join("|");
    },
    debug: () => s.text[0],
  });
  const invalidate = () => {
    invalidateGauges();
    invalidateDigits();
  };
  // A new scale, ballistics mode or Target changes how the same reading is drawn.
  useLayoutEffect(() => {
    invalidateGauges();
    invalidateDigits();
  }, [floorDb, ceilingDb, targetDb, invalidateGauges, invalidateDigits]);

  function resetPeakAndClip() {
    resetAdvancedMeterPeakAndClip(s);
    invalidate();
  }

  const footerRef = (i: number) => (el: HTMLSpanElement | null) => {
    footerRefs.current[i] = el;
  };

  return (
    <div className="advanced-db-meter">
      <DbGraduation floorDb={floorDb} ceilingDb={ceilingDb} graduationDb={graduationDb} />
      <div ref={gaugesRef} className="advanced-db-meter__gauges">
        <div className="advanced-db-meter__column">
          <GaugeBar gaugeRef={leftGauge} />
        </div>
        <div className="advanced-db-meter__column">
          <GaugeBar gaugeRef={rightGauge} />
        </div>
        {targetDb !== undefined && onTargetChange && onTargetCommit && (
          <TargetLine
            db={targetDb}
            floorDb={floorDb}
            ceilingDb={ceilingDb}
            onChange={onTargetChange}
            onCommit={onTargetCommit}
          />
        )}
      </div>
      <div className="advanced-db-meter__labels">
        <span className="advanced-db-meter__label">{channelLabels[0]}</span>
        <span className="advanced-db-meter__label">{channelLabels[1]}</span>
      </div>
      <div className="advanced-db-meter__footer">
        {!compact && (
          <>
            <div className="advanced-db-meter__footer-row">
              <span className="advanced-db-meter__footer-label">peak</span>
              <span ref={footerRef(0)} className="advanced-db-meter__footer-value" />
              <span ref={footerRef(1)} className="advanced-db-meter__footer-value" />
            </div>
            <div className="advanced-db-meter__footer-row">
              <span className="advanced-db-meter__footer-label">rms</span>
              <span ref={footerRef(2)} className="advanced-db-meter__footer-value" />
              <span ref={footerRef(3)} className="advanced-db-meter__footer-value" />
            </div>
            <div className="advanced-db-meter__footer-row">
              <span className="advanced-db-meter__footer-label">true</span>
              <span ref={footerRef(4)} className="advanced-db-meter__footer-value" />
              <span ref={footerRef(5)} className="advanced-db-meter__footer-value" />
            </div>
          </>
        )}
        <div className="advanced-db-meter__footer-row advanced-db-meter__footer-row--max-clip">
          <span className="advanced-db-meter__footer-label">max</span>
          <span ref={footerRef(6)} className="advanced-db-meter__footer-value" />
          <span className="advanced-db-meter__footer-label">clip</span>
          <span ref={footerRef(7)} className="advanced-db-meter__footer-value" />
          <button type="button" className="nodrag ghost-button advanced-db-meter__reset-button" onClick={resetPeakAndClip} title="Reset max peak and clip count">
            ↺
          </button>
        </div>
        {onScaleChange && onBallisticsChange && (
          <div className="advanced-db-meter__footer-row advanced-db-meter__footer-row--selects">
            <label className="advanced-db-meter__select-label">
              Scale
              <Select
                className="select--compact advanced-db-meter__select"
                value={SCALE_OPTIONS.indexOf(scale)}
                options={SCALE_OPTIONS.map((label, i) => ({ value: i, label: label }))}
                onChange={(v) => onScaleChange(scaleFromIndex(v))}
              />
            </label>
            <label className="advanced-db-meter__select-label">
              Ball
              <Select
                className="select--compact advanced-db-meter__select"
                value={BALLISTICS_OPTIONS.indexOf(ballistics ?? "Digital")}
                options={BALLISTICS_OPTIONS.map((label, i) => ({ value: i, label: label }))}
                onChange={(v) => onBallisticsChange(ballisticsFromIndex(v))}
              />
            </label>
            {channelMode !== undefined && onChannelModeChange && (
              <label className="advanced-db-meter__select-label">
                Channels
                <Select
                  className="select--compact advanced-db-meter__select"
                  value={CHANNEL_MODE_OPTIONS.indexOf(channelMode)}
                  options={CHANNEL_MODE_OPTIONS.map((label, i) => ({ value: i, label }))}
                  onChange={(v) => onChannelModeChange(channelModeFromIndex(v))}
                />
              </label>
            )}
          </div>
        )}
      </div>
    </div>
  );
}
