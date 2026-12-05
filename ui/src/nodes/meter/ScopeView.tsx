/**
 * Oscilloscope view: filled min/max envelope from ScopeCapture.
 * Arrays arrive only while active, 128 or 512 points.
 * MeterProcessor resolves tempo sync against BPM.
 * The UI only mirrors Sync, Division and Mod.
 * With Sync off, a free-running ms window shows.
 */
import { useLayoutEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizCornerLabel, vizShape, vizVLine, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_WAVE_PEAK_ALPHA } from "@/lib/viz/vizStyle";
import { NoteLengthMenu } from "@/lib/length/NoteLengthMenu";
import { Switch } from "@/lib/Switch";
import { QUALITY_OPTIONS, qualityFromIndex, type MeterQuality } from "@/nodes/meterShared";
import { Select } from "@/lib/Select";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";

function scopeLabels(ctx: CanvasRenderingContext2D, box: VizBox): void {
  vizCornerLabel(ctx, box, "+1", "tl");
  vizCornerLabel(ctx, box, "-1", "bl");
}

const WINDOW_MS_MIN = 5;
const WINDOW_MS_MAX = 2000;

// Commits once per drag or entry, avoiding undo spam.
function WindowMsInput({ windowMs, onCommit }: { windowMs: number; onCommit: (ms: number) => void }) {
  return (
    <DragNumberInput
      className="field-input scope-view__window-input"
      min={WINDOW_MS_MIN}
      max={WINDOW_MS_MAX}
      decimals={0}
      value={Math.round(windowMs)}
      onCommit={(ms) => {
        if (ms !== null) onCommit(ms);
      }}
    />
  );
}

export function ScopeView({
  nodeId,
  sync,
  division,
  mod,
  quality,
  windowMs,
  onSyncChange,
  onDivisionChange,
  onModChange,
  onQualityChange,
  onWindowMsChange,
}: {
  nodeId: number;
  sync: boolean;
  division: number;
  mod: number;
  quality: MeterQuality;
  windowMs: number;
  onSyncChange: (sync: boolean) => void;
  onDivisionChange: (division: number) => void;
  onModChange: (mod: number) => void;
  onQualityChange: (quality: MeterQuality) => void;
  onWindowMsChange: (ms: number) => void;
}) {
  // Only capture presence is React state. Trace paints on overlay.
  const hasTrace = useLiveSelector("meterNodeState", nodeId, (m) =>
    Math.min(m?.scopeMin?.length ?? 0, m?.scopeMax?.length ?? 0) > 0
  );
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const points = useRef(0);
  const hovered = useRef(false);

  const { active, invalidate, remeasure } = useLiveSlot({
    kind: "meter.scope",
    sources: [{ channel: "meterNodeState", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const m = liveStore.get("meterNodeState", nodeId);
      const min = m?.scopeMin ?? [];
      const max = m?.scopeMax ?? [];
      const count = Math.min(min.length, max.length);
      points.current = count;
      const box = insideBorder(part);
      if (count === 0 || box.w <= 0) return;
      ctx.beginPath();
      ctx.rect(box.x, box.y, box.w, box.h);
      ctx.clip();
      const stepX = box.w / Math.max(1, count - 1);
      const mid = box.y + box.h / 2;
      const amp = box.h / 2 - 1;
      const toY = (v: number) => mid - Math.max(-1, Math.min(1, v)) * amp;
      // Min/max envelope as one filled, outlined shape.
      const path = new Path2D();
      for (let i = 0; i < count; i++) (i === 0 ? path.moveTo(box.x, toY(max[i])) : path.lineTo(box.x + i * stepX, toY(max[i])));
      for (let i = count - 1; i >= 0; i--) path.lineTo(box.x + i * stepX, toY(min[i]));
      path.closePath();
      vizShape(ctx, "audio", { area: path, line: path }, { fillAlpha: VIZ_WAVE_PEAK_ALPHA });
      if (hovered.current) scopeLabels(ctx, box);
    },
    debug: () => {
      const m = liveStore.get("meterNodeState", nodeId)?.scopeMax;
      return m === undefined ? 0 : Math.round(m.reduce((a, v) => a + v, 0) * 1000);
    },
  });
  // The canvas mounts when the first capture arrives.
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [hasTrace, remeasure, invalidate]);
  return (
    <div className="meter-view">
      <div className="meter-view__plot">
        {!hasTrace ? (
          <div className="meter-node__stub-view">
            <span className="meter-node__stub-view-note">No signal yet</span>
          </div>
        ) : (
          <VizCanvas
            ref={canvasRef}
            deps={[active]}
            hoverLabels={!active}
            onHoverChange={(h) => {
              hovered.current = h;
              invalidate();
            }}
            draw={({ ctx, box, hover }) => {
              for (let i = 1; i < 4; i++) vizVLine(ctx, box, box.x + (i / 4) * box.w);
              vizZeroLine(ctx, box, box.y + box.h / 2);
              if (hover && !active) scopeLabels(ctx, box);
            }}
          />
        )}
      </div>
      <div className="meter-view__controls">
        <label className="meter-view__switch">
          <Switch checked={sync} onChange={onSyncChange} />
          Sync
        </label>
        {sync ? (
          <NoteLengthMenu
            className="scope-view__length-menu"
            divisionIndex={Math.round(division)}
            onDivisionChange={onDivisionChange}
            modIndex={Math.round(mod)}
            onModChange={onModChange}
          />
        ) : (
          <label className="advanced-db-meter__select-label">
            Window
            <WindowMsInput windowMs={windowMs} onCommit={onWindowMsChange} />
            <span className="scope-view__window-unit">ms</span>
          </label>
        )}
        <label className="advanced-db-meter__select-label">
          Quality
          <Select
            className="select--compact advanced-db-meter__select"
            value={QUALITY_OPTIONS.indexOf(quality)}
            options={QUALITY_OPTIONS.map((label, i) => ({ value: i, label: label }))}
            onChange={(v) => onQualityChange(qualityFromIndex(v))}
          />
        </label>
      </div>
    </div>
  );
}
