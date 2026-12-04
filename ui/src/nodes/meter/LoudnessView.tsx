/**
 * The Loudness view (the removed spec 2026-08-30-meter-node-views-design (git history)'s Phase 4, "Remaining views") — Momentary/Short-term/Integrated
 * LUFS and Loudness Range numerics, a draggable-by-select LoudnessTarget
 * reference line, and a frontend-only scrolling history graph of
 * short-term loudness.
 *
 * MeterProcessor's own LoudnessMeter (Source/Nodes/Analysis/LoudnessMeter.h)
 * publishes only the CURRENT four readings, not a history. The two-minute
 * history lives in the node's session (meter/meterSession.ts), which keeps
 * filling while this view is hidden, so a tab switch no longer empties it.
 */
import { useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { linePaths, vizHLine, vizLabel, vizShape, type VizBox } from "@/lib/viz/vizDraw";
import { vizPalette } from "@/lib/viz/vizStyle";
import { clearLoudnessHistory, LOUDNESS_BUCKETS, loudnessAt, type MeterSession } from "@/nodes/meter/meterSession";
import { Select } from "@/lib/Select";
import { Switch } from "@/lib/Switch";
import { levelToDb } from "@/nodes/meterShared";
import { tokenColor } from "@/live/overlay/slotStyle";
import * as bridge from "@/bridge";

// Source/Graph/GraphTypes.h's kMeterLoudnessTargetParamId — stepped index
// 0..3, in this exact order. -24 was appended last so a saved index keeps
// its meaning.
export const LOUDNESS_TARGET_OPTIONS = [-14, -16, -23, -24] as const;
export type LoudnessTarget = (typeof LOUDNESS_TARGET_OPTIONS)[number];

// Each target's true-peak ceiling, dBTP: streaming (-14) and Apple (-16) at
// -1, EBU R128 (-23) at -1, ATSC A/85 (-24) at -2. TP max turns red above it.
const TARGET_CEILING_DBTP: Record<LoudnessTarget, number> = { [-14]: -1, [-16]: -1, [-23]: -1, [-24]: -2 };

function formatDb(value: number): string {
  return Number.isFinite(value) && value > -99 ? value.toFixed(1) : "−∞";
}

export function loudnessTargetFromIndex(index: number): LoudnessTarget {
  return LOUDNESS_TARGET_OPTIONS[Math.round(index)] ?? LOUDNESS_TARGET_OPTIONS[0];
}

// LoudnessMeter.h's own silence-floor sentinel (-100 LUFS, published when
// z == 0 - see that class's own comment) - shown as "-inf" rather than a
// literal "-100.0", matching how a real loudness meter reads true silence.
const SILENCE_SENTINEL_LUFS = -100;

function formatLufs(value: number): string {
  return value <= SILENCE_SENTINEL_LUFS + 1 ? "−∞" : value.toFixed(1);
}

// The graph's range follows the target: 30 LU below it to 12 LU above, so
// a mix near its target sits in the middle third instead of a fixed -60..0
// scale where music only used the top. Guides every 12 LU under the target,
// and a +/-1 LU tolerance band around it.
const RANGE_BELOW_LU = 30;
const RANGE_ABOVE_LU = 12;
const TOLERANCE_LU = 1;

// Height fraction from the top, 0..1, for a reading against `target`.
function lufsTopFrac(lufs: number, target: number): number {
  const floor = target - RANGE_BELOW_LU;
  const ceiling = target + RANGE_ABOVE_LU;
  const clamped = Math.max(floor, Math.min(ceiling, lufs));
  return 1 - (clamped - floor) / (ceiling - floor);
}

function guideLufs(target: number): number[] {
  return [target - 12, target - 24];
}

function loudnessLabels(ctx: CanvasRenderingContext2D, box: VizBox, target: number): void {
  const y = (lufs: number) => box.y + lufsTopFrac(lufs, target) * box.h;
  for (const g of guideLufs(target)) vizLabel(ctx, String(g), box.x + 3, y(g) - 2, "left", "bottom");
  vizLabel(ctx, `${target} LUFS`, box.x + box.w - 3, y(target + TOLERANCE_LU) - 2, "right", "bottom");
}

// Draws the session's two-minute short-term history, newest at the right
// edge. Each unbroken run of buckets is its own filled segment; a NaN bucket
// (no push: node off screen, or nothing changed) is a gap.
function drawHistory(ctx: CanvasRenderingContext2D, box: VizBox, session: MeterSession, target: number): void {
  const y = (lufs: number) => box.y + lufsTopFrac(lufs, target) * box.h;
  const x = (i: number) => box.x + (i / (LOUDNESS_BUCKETS - 1)) * box.w;
  let run: number[] = [];
  const flush = () => {
    if (run.length >= 4) vizShape(ctx, "audio", linePaths(run, box.y + box.h));
    run = [];
  };
  for (let i = 0; i < LOUDNESS_BUCKETS; i++) {
    const v = loudnessAt(session.loudness, i);
    if (Number.isNaN(v)) {
      flush();
      continue;
    }
    run.push(x(i), y(v));
  }
  flush();
}

export function LoudnessView({
  nodeId,
  session,
  target,
  resetOnPlay,
  onTargetChange,
  onResetOnPlayChange,
}: {
  nodeId: number;
  session: MeterSession;
  target: LoudnessTarget;
  resetOnPlay: boolean;
  onTargetChange: (target: LoudnessTarget) => void;
  onResetOnPlayChange: (on: boolean) => void;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const valueRefs = useRef<Array<HTMLSpanElement | null>>([]);

  // The trail grows once per push (onData, so a dropped frame drops no
  // history); the history line and the four readouts are painted on the live
  // overlay, over the static canvas (which keeps the grid and target line).
  const hovered = useRef(false);
  const { active, invalidate } = useLiveSlot({
    kind: "meter.loudness",
    sources: [{ channel: "meterNodeState", key: nodeId }],
    parts: () => [canvasRef.current, ...valueRefs.current.slice(0, 6)],
    draw(ctx, [plot, ...values]) {
      const m = liveStore.get("meterNodeState", nodeId);
      const integrated = m?.lufsIntegrated ?? -100;
      const tpMaxDb = levelToDb(m?.truePeakMax ?? 0);
      // Peak to loudness ratio: true-peak max over integrated loudness.
      const plr = integrated > SILENCE_SENTINEL_LUFS + 1 && Number.isFinite(tpMaxDb) ? tpMaxDb - integrated : Number.NaN;
      const text = [
        formatLufs(m?.lufsMomentary ?? -100),
        formatLufs(m?.lufsShortTerm ?? -100),
        formatLufs(integrated),
        (m?.loudnessRange ?? 0).toFixed(1),
        formatDb(tpMaxDb),
        Number.isNaN(plr) ? "−" : plr.toFixed(1),
      ];
      const over = tpMaxDb > TARGET_CEILING_DBTP[target];
      values.forEach((v, i) => drawTextIn(ctx, v, text[i], i === 4 && over ? tokenColor("red-400") : undefined));
      const box = insideBorder(plot);
      if (box.w > 0) {
        ctx.save();
        ctx.beginPath();
        ctx.rect(box.x, box.y, box.w, box.h);
        ctx.clip();
        drawHistory(ctx, box, session, target);
        ctx.restore();
      }
      if (box.w > 0 && hovered.current) loudnessLabels(ctx, box, target);
    },
    debug: () => loudnessAt(session.loudness, LOUDNESS_BUCKETS - 1),
  });
  // The target label is painted by the slot.
  useLayoutEffect(() => {
    invalidate();
  }, [target, invalidate]);
  const valueRef = (i: number) => (el: HTMLSpanElement | null) => {
    valueRefs.current[i] = el;
  };
  return (
    <div className="meter-view">
      <div className="meter-view__plot">
        <VizCanvas
          ref={canvasRef}
          deps={[target, active]}
          hoverLabels={!active}
          onHoverChange={(h) => {
            hovered.current = h;
            invalidate();
          }}
          draw={({ ctx, box, hover }) => {
            const y = (lufs: number) => box.y + lufsTopFrac(lufs, target) * box.h;
            for (const g of guideLufs(target)) vizHLine(ctx, box, y(g));
            // The tolerance band, then the target itself as a neutral reference line.
            const top = y(target + TOLERANCE_LU);
            ctx.fillStyle = vizPalette().grid;
            ctx.fillRect(box.x, top, box.w, y(target - TOLERANCE_LU) - top);
            vizHLine(ctx, box, y(target), vizPalette().markerSoft, [3, 2]);
            if (hover && !active) loudnessLabels(ctx, box, target);
          }}
        />
      </div>
      <div className="meter-view__readout">
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">M</span>
          <span ref={valueRef(0)} className="meter-view__stat-value" />
        </div>
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">S</span>
          <span ref={valueRef(1)} className="meter-view__stat-value" />
        </div>
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">I</span>
          <span ref={valueRef(2)} className="meter-view__stat-value" />
        </div>
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">LRA</span>
          <span ref={valueRef(3)} className="meter-view__stat-value" />
        </div>
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">TP max</span>
          <span ref={valueRef(4)} className="meter-view__stat-value" />
        </div>
        <div className="meter-view__stat">
          <span className="meter-view__stat-label">PLR</span>
          <span ref={valueRef(5)} className="meter-view__stat-value" />
        </div>
      </div>
      <div className="meter-view__controls">
        <label className="advanced-db-meter__select-label">
          Target
          <Select
            className="select--compact advanced-db-meter__select"
            value={LOUDNESS_TARGET_OPTIONS.indexOf(target)}
            options={LOUDNESS_TARGET_OPTIONS.map((lufs, i) => ({
              value: i,
              label: `${lufs} LUFS, ${TARGET_CEILING_DBTP[lufs]} dBTP`,
            }))}
            onChange={(v) => onTargetChange(loudnessTargetFromIndex(v))}
          />
        </label>
        <label className="meter-view__switch">
          <Switch checked={resetOnPlay} onChange={onResetOnPlayChange} />
          Reset on play
        </label>
        <button
          type="button"
          className="nodrag ghost-button meter-view__reset"
          title="Reset integrated loudness, LRA and true-peak max"
          onClick={() => {
            void bridge.resetMeterLoudness(nodeId);
            clearLoudnessHistory(session.loudness);
            invalidate();
          }}
        >
          Reset
        </button>
      </div>
    </div>
  );
}
