/**
 * Loudness view: LUFS readouts, LRA, target line, history graph.
 * History lives in meterSession.ts, surviving tab switches.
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

// Order mirrors kMeterLoudnessTargetParamId in GraphTypes.h.
// -24 is last so saved indices keep meaning.
export const LOUDNESS_TARGET_OPTIONS = [-14, -16, -23, -24] as const;
export type LoudnessTarget = (typeof LOUDNESS_TARGET_OPTIONS)[number];

// True-peak ceiling per target, dBTP. TP max turns red above.
const TARGET_CEILING_DBTP: Record<LoudnessTarget, number> = { [-14]: -1, [-16]: -1, [-23]: -1, [-24]: -2 };

function formatDb(value: number): string {
  return Number.isFinite(value) && value > -99 ? value.toFixed(1) : "−∞";
}

export function loudnessTargetFromIndex(index: number): LoudnessTarget {
  return LOUDNESS_TARGET_OPTIONS[Math.round(index)] ?? LOUDNESS_TARGET_OPTIONS[0];
}

// LoudnessMeter's silence sentinel, shown as "-inf".
const SILENCE_SENTINEL_LUFS = -100;

function formatLufs(value: number): string {
  return value <= SILENCE_SENTINEL_LUFS + 1 ? "−∞" : value.toFixed(1);
}

// Range follows the target, keeping mixes mid-graph.
const RANGE_BELOW_LU = 30;
const RANGE_ABOVE_LU = 12;
const TOLERANCE_LU = 1;

// Reading's height fraction from the top, 0..1.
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

// NaN buckets are gaps: no push happened.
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

  // History grows on data, so dropped frames lose nothing.
  // Moving parts paint on the live overlay.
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
            // Tolerance band, then the neutral target line.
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
