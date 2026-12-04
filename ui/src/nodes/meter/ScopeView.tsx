/**
 * The Oscilloscope view (the removed spec 2026-08-30-meter-node-views-design (git history)'s Phase 4, "Remaining views") — one filled waveform trace built
 * from ScopeCapture's own min/max pairs (Source/Nodes/Analysis/
 * ScopeCapture.h), pushed at ~30Hz as meter-node-update's optional
 * `scopeMin`/`scopeMax` fields, present only while this view is active.
 *
 * Rendered as a single closed SVG `<path>` tracing max forward then min in
 * reverse (the conventional "envelope" waveform fill), rather than the
 * design spec's literal "one SVG polyline" — a filled envelope reads far
 * more like a real oscilloscope trace than a single centerline would, and
 * still costs exactly one path element, same "SVG is the default, cheap
 * enough at this element count" reasoning every other view in this
 * directory except SpectrogramView.tsx already follows. `scopeMin`/
 * `scopeMax` are variable-length (ScopeQuality's own 128/512 point count,
 * see below) rather than the fixed 128 they used to be — the path builder
 * already reads `count` off the arrays themselves, so no change was needed
 * there.
 *
 * Meter node polish round 2 (user-reported) replaces the old plain
 * millisecond Window input with real tempo sync: ScopeSync/ScopeDivision/
 * ScopeMod (kMeterScopeSyncParamId/kMeterScopeDivisionParamId/
 * kMeterScopeModParamId) are real backend params — MeterProcessor itself
 * resolves them against the live playhead BPM each block (see that class's
 * own comment), so this component only ever mirrors the choice, it never
 * computes a millisecond value itself. While Sync is On, the division/mod
 * pair is edited via the same NoteLengthMenu (lib/length/) every other
 * tempo-synced Rate/Division param in this app already uses (DelayNode's
 * own Sync/Division/Mod control being the closest sibling); while Off, the
 * original free-running ScopeWindow ms input (kMeterScopeWindowParamId)
 * reappears. ScopeQuality (kMeterScopeQualityParamId) is a second real
 * backend param — forwarded to ScopeCapture::setResolution, Low/High
 * choosing 128 or 512 published points per capture.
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

// Drag or click to type. Commits once per drag or typed Enter/blur:
// committing per step or keystroke made an undo step each.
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
  // Only whether a capture exists is React state; the trace itself is painted
  // on the live overlay over the static canvas (its grid and zero line).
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
      // The min/max envelope as one solid shape, outlined in the edge color.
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
