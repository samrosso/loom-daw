/**
 * Shared dB meter math and gauges.
 * Used by Mixer, Meter and Output nodes.
 */
import { memo, useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import type { LiveSource } from "@/live/useLive";
import type { PartRect } from "@/live/overlay/LiveOverlay";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, glow, noGlow, tokenColor } from "@/live/overlay/slotStyle";
import { Select } from "@/lib/Select";

/**
 * Why helpers are closures and meters paint on overlay.
 *
 * Rendering per tick, even DOM writes, cost GPU rasterizing.
 * So only static markup stays in the DOM.
 * LiveOverlay.ts paints the moving parts on one canvas.
 *
 * Each helper steps only when its reading changes.
 * So repeated draws are idempotent.
 */

// useRef(make()) would allocate on every render.
export function useLazyRef<T extends object>(make: () => T): T {
  const ref = useRef<T | null>(null);
  if (ref.current === null) ref.current = make();
  return ref.current;
}
// +3 matches MixerProcessor::maxLevelDb, giving boost headroom.
// Readouts stay uncapped past the ceiling.
export const METER_FLOOR_DB = -60;
export const METER_CEILING_DB = 3;

export function levelToDb(level: number): number {
  return level > 0 ? 20 * Math.log10(level) : METER_FLOOR_DB;
}

// Clamps a raw reading to the floor.
export function clampDb(db: number): number {
  return Math.max(METER_FLOOR_DB, db);
}

// 0 floor to 1 ceiling.
export function dbToPct(db: number): number {
  return Math.min(1, Math.max(0, (db - METER_FLOOR_DB) / (METER_CEILING_DB - METER_FLOOR_DB)));
}

export function meterColor(db: number): string {
  if (db >= -1) return tokenColor("red-400"); // at/near 0dBFS
  if (db >= -6) return tokenColor("amber-400"); // hot
  return tokenColor("emerald-400"); // normal: a status green, not the accent
}

// Scale marks, top first.
// +3 is omitted: it would overlap the 0 label.
export const METER_GRADUATION_DB = [0, -6, -12, -18, -24, -30, -36, -48, -60];

// kMeterScaleParamId order. Index 0 stays "-60".
export const SCALE_OPTIONS = ["-60", "-90", "-48", "-36"] as const;
export type MeterScale = (typeof SCALE_OPTIONS)[number];

export function scaleFromIndex(index: number): MeterScale {
  return SCALE_OPTIONS[Math.round(index)] ?? SCALE_OPTIONS[0];
}

// Scales change floor and ladder only.
// Module scope keeps graduationDb stable for memo.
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

// kMeterBallisticsParamId order.
// Reshapes only the peak gauge, frontend only.
export const BALLISTICS_OPTIONS = ["Digital", "VU", "PPM"] as const;
export type MeterBallistics = (typeof BALLISTICS_OPTIONS)[number];

export function ballisticsFromIndex(index: number): MeterBallistics {
  return BALLISTICS_OPTIONS[Math.round(index)] ?? BALLISTICS_OPTIONS[0];
}

// kMeterChannelModeParamId, stepped 0..1.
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

// Peak hold: snaps up, holds, then falls.
// Keeps brief transients legible. Steps on change only.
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

// Slows digits to about 4 updates a second.
// "max" catches transients; "latest" samples.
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

/** Values a live meter draws each frame. */
export interface LevelReading {
  peakLeft: number;
  peakRight: number;
  // Post-ballistics gauge level; else the peak shows.
  levelLeft?: number;
  levelRight?: number;
  rmsLeft: number;
  rmsRight: number;
  truePeakLeft: number;
  truePeakRight: number;
  clipCount: number;
}

/**
 * Live keys to watch, plus a reader.
 * Cheap to rebuild: only `subs` content matters.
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

/** One edge tap, for the Output meter. */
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

/** One edge tap, for Mixer and BandSplitter. */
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

/** Peak/RMS from a node live state. */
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
// Sparse in-track lines. 0dB is brighter as unity.
const CHANNEL_METER_GRADUATION_DB = [-12, 0];

// Linear in dB. -48 would collide with -60.
const SCALE_MARKS_DB = [-60, -36, -24, -12, 0];

export function DbScale() {
  return (
    <div className="db-scale" aria-hidden="true">
      {SCALE_MARKS_DB.map((db) => (
        <span key={db} className="db-scale__mark" style={{ left: `${dbToPct(db) * 100}%` }}>
          {db}
        </span>
      ))}
    </div>
  );
}

// Gain knob beside a viz panel: meter, then dB scale.
// The meter takes className "level-zone__meter".
export function LevelZone({ knob, meter }: { knob?: React.ReactNode; meter: React.ReactNode }) {
  return (
    <div className="level-zone">
      {knob && <div className="level-zone__knob">{knob}</div>}
      <div className="level-zone__panel node-box__visualizer">
        {meter}
        <DbScale />
      </div>
    </div>
  );
}

/**
 * Per-channel meter: RMS fill, Peak overlay, hold tick.
 * The clip LED follows held peak, so overshoots show.
 * Everything moving is one overlay slot.
 */
export function ChannelDbMeter({
  source,
  gain = 1,
  disabledTitle,
  markerDb,
  className = "",
}: {
  source: ChannelSource;
  // Mixer scales the pre-fader tap by Level/Mute.
  gain?: number;
  // Set-level tick, taller than the hold tick.
  markerDb?: number;
  // Tooltip when there is no live edge.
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
        // Lines are clipped to the track by hand.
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
        if (markerDb !== undefined) {
          ctx.fillStyle = tokenColor("neutral-300");
          ctx.fillRect(Math.max(track.x, track.x + dbToPct(markerDb) * track.w - 1), track.y - 2, 1, track.h + 4);
        }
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
  // A changed gain needs an immediate redraw.
  useLayoutEffect(() => {
    invalidate();
  }, [gain, markerDb, invalidate]);

  // Written on hover, avoiding per-tick DOM writes.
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
// Draggable Target line: position maps directly to dB.
// Only the thin handle band takes pointer events.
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
        // Cancel still commits, or the preview escapes undo.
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

// RMS fill, Peak overlay and hold tick.
// Width is CSS-driven so bars grow with the node.
const GaugeBar = memo(function GaugeBar({ gaugeRef }: { gaugeRef: React.Ref<HTMLDivElement> }) {
  return <div ref={gaugeRef} className="advanced-db-meter__gauge" />;
});
// Memoized; scaleConfig returns stable objects.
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

// L/R meter, source-agnostic via LevelSource.
// Re-renders only on settings or callback changes.
/**
 * Level view state: holds, readouts, latch, clip baseline.
 * Outlives the view in the Meter node's session.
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
    // Safe: ~300ms release spans several pushes.
    maxPeakDb: -Infinity,
    peakForLatch: -Infinity,
    // Counter minus a baseline; reset needs no bridge.
    // Clamped in case the backend counter resets.
    clipBaseline: null as number | null,
    // Latest levels and digit strings.
    cur: { peakLeftDb: METER_FLOOR_DB, peakRightDb: METER_FLOOR_DB, rmsLeftDb: METER_FLOOR_DB, rmsRightDb: METER_FLOOR_DB, heldLeftDb: METER_FLOOR_DB, heldRightDb: METER_FLOOR_DB },
    text: [] as string[],
    // For the debug API.
    lastDraw: { peakLeftDb: METER_FLOOR_DB, rmsLeftDb: METER_FLOOR_DB, footer0: "" },
  };
}
export type AdvancedMeterState = ReturnType<typeof createAdvancedMeterState>;

// Advances filters and holds. Idempotent per reading.
export function stepAdvancedMeter(s: AdvancedMeterState, source: LevelSource): void {
  const r = s.reading;
  source.read(r);
  const rawPeakLeftDb = clampDb(levelToDb(r.peakLeft));
  const rawPeakRightDb = clampDb(levelToDb(r.peakRight));
  // Source's ballistic level, else peak.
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

  // Peak and true peak show interval max.
  // PEAK digits ignore gauge ballistics.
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

/** Restarts max and clip from current values. */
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
  // Only shown in its select.
  ballistics?: MeterBallistics;
  // Meter node only: draggable Target line.
  targetDb?: number;
  // Selects render only with both callbacks.
  onScaleChange?: (scale: MeterScale) => void;
  onBallisticsChange?: (ballistics: MeterBallistics) => void;
  onTargetChange?: (db: number) => void;
  onTargetCommit?: (db: number) => void;
  // Keeps only MAX and CLIP.
  compact?: boolean;
  // External state; otherwise lost on unmount.
  state?: AdvancedMeterState;
  // L/R or M/S.
  channelLabels?: readonly [string, string];
  // Channels select, shown when given.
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
  // Per mount: remounts must paint digits once.
  const drawn = useLazyRef(() => ({ text: "" }));
  const step = () => stepAdvancedMeter(s, source);

  // Gauges and Target change at push rate.
  const { invalidate: invalidateGauges } = useLiveSlot({
    kind: "meter.advanced",
    sources: source.subs,
    // Gauges plus their area, for the Target.
    parts: () => [leftGauge.current, rightGauge.current, gaugesRef.current],
    draw(ctx, parts) {
      step();
      const c = s.cur;
      const pct = (db: number) => (ceilingDb > floorDb ? Math.min(1, Math.max(0, (db - floorDb) / (ceilingDb - floorDb))) : 0);
      const peakFill = tokenColor("sky-300", 0.35);
      // No clip paths: they cost per frame.
      const drawGauge = (g: PartRect, rmsDb: number, peakDb: number, heldPeakDb: number) => {
        if (g.w <= 0) return;
        const rmsH = g.h * pct(rmsDb);
        ctx.fillStyle = meterColor(rmsDb);
        ctx.fillRect(g.x, g.y + g.h - rmsH, g.w, rmsH);
        const peakH = g.h * pct(peakDb);
        ctx.fillStyle = peakFill;
        ctx.fillRect(g.x, g.y + g.h - peakH, g.w, peakH);
        // 2px hold mark.
        ctx.fillStyle = "rgb(255 255 255 / 0.9)";
        ctx.fillRect(g.x, g.y + g.h - g.h * pct(heldPeakDb) - 2, g.w, 2);
      };
      drawGauge(parts[0], c.rmsLeftDb, c.peakLeftDb, c.heldLeftDb);
      drawGauge(parts[1], c.rmsRightDb, c.peakRightDb, c.heldRightDb);

      // Target paints after the fills it crosses.
      const area = parts[2];
      if (targetDb !== undefined && area.w > 0) {
        ctx.fillStyle = tokenColor("amber-400", 0.5);
        ctx.fillRect(area.x, area.y + area.h * (1 - pct(targetDb)), area.w, 1);
      }
    },
    debug: () => s.lastDraw,
  });
  // Digits redraw only on string change; costliest part.
  const { invalidate: invalidateDigits } = useLiveSlot({
    kind: "meter.advanced.digits",
    sources: source.subs,
    // Compact never mounts 0-5; holes read null.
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
  // Settings changes redraw the same reading.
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
