/**
 * Granular node: grains from a sample or live ring.
 * Sample mode draws peaks once as static SVG.
 * Live mode paints pushed ring history on the overlay.
 * Newest sits left, which is Position 0.
 * Grain dots paint from granular-state-update.
 */
import { memo, useEffect, useRef, useState, type PointerEvent, type RefObject } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamChips, ParamSwitch } from "@/nodes/ParamChips";
import { useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { SamplePicker } from "@/nodes/SamplePicker";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { screenPx, vizMarker, vizWaveform, vizZeroLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizPalette } from "@/lib/viz/vizStyle";
import {
  pointerFraction,
  SampleWaveformStatus,
  useSampleWaveform,
  WaveformPlaceholder,
  WaveformTimes,
} from "@/lib/viz/SampleWaveform";
import { useIsOverview } from "@/OverviewContext";
import { clamp } from "@/lib/math";
import { formatSeconds } from "@/lib/format";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { liveStore } from "@/live/liveStore";
import type { ParamDescriptor, SampleWaveformWindow } from "@/types";
import {
  ATTACK_PARAM_ID,
  DECAY_PARAM_ID,
  DENSITY_PARAM_ID,
  DRONE_PARAM_ID,
  GAIN_PARAM_ID,
  GRAIN_SIZE_PARAM_ID,
  LIVE_BUFFER_SECONDS,
  LIVE_SOURCE_INDEX,
  PAN_SPREAD_PARAM_ID,
  PITCH_PARAM_ID,
  PITCH_SPREAD_PARAM_ID,
  POSITION_PARAM_ID,
  RELEASE_PARAM_ID,
  REVERSE_PARAM_ID,
  SOURCE_LABELS,
  SOURCE_PARAM_ID,
  SPRAY_PARAM_ID,
  SUSTAIN_PARAM_ID,
  WINDOW_LABELS,
  WINDOW_PARAM_ID,
} from "@/nodes/granularShared";

const WAVEFORM_WIDTH = 232;
const WAVEFORM_HEIGHT = VIZ_HEIGHT.standard;
const WAVEFORM_MARGIN = 2;

const SOURCE_CHOICES = [
  { label: SOURCE_LABELS[0], title: "Grains read from a loaded audio file" },
  { label: SOURCE_LABELS[1], title: "Grains read the last 8 seconds of Audio In" },
] as const;

const WINDOW_TITLES = [
  "Smooth bell: the classic grain",
  "Linear in, linear out",
  "Flat top with short fades: fuller grains",
  "Fast attack, falling tail: plucky grains",
];
const WINDOW_OPTIONS = WINDOW_LABELS.map((label, i) => ({ label, title: WINDOW_TITLES[i] }));

/** Marker positions, in viewBox units. */
interface Markers {
  positionX: number;
  sprayLeft: number;
  sprayRight: number;
  grainRight: number;
}

function markersFor(position: number, sprayMs: number, grainSizeMs: number, seconds: number): Markers {
  const positionX = clamp(position, 0, 1) * WAVEFORM_WIDTH;
  const sprayPx = seconds > 0 ? (sprayMs / 1000 / seconds) * WAVEFORM_WIDTH : 0;
  const grainPx = seconds > 0 ? (grainSizeMs / 1000 / seconds) * WAVEFORM_WIDTH : 0;
  return {
    positionX,
    sprayLeft: Math.max(0, positionX - sprayPx),
    sprayRight: Math.min(WAVEFORM_WIDTH, positionX + sprayPx),
    grainRight: Math.min(WAVEFORM_WIDTH, positionX + grainPx),
  };
}

// Deterministic scatter so dots don't stack.
function grainOffset(index: number): number {
  return (((index * 37) % 11) - 5) / 5;
}

/** Overlay slot: Live peaks and markers, then grains. */
function useGrainSlot(canvasRef: RefObject<HTMLCanvasElement | null>, nodeId: number, live: boolean, markers: Markers) {
  const state = useRef({ live, markers });
  state.current = { live, markers };
  const lastCount = useRef(0);

  const slot = useLiveSlot({
    kind: "granular.grains",
    sources: [{ channel: "granularStates", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0) return;
      const cy = box.y + box.h / 2;
      const data = liveStore.get("granularStates", nodeId);
      const { live: isLive, markers: m } = state.current;

      if (isLive) {
        const peaks = data?.live ? data.livePeaks : null;
        if (peaks && peaks.length > 0) {
          const lo = new Float32Array(peaks.length);
          for (let k = 0; k < peaks.length; k++) lo[k] = -peaks[k];
          vizWaveform(ctx, box, lo, peaks, { margin: WAVEFORM_MARGIN });
        }
        paintMarkers(ctx, box, m, false);
      }

      const grains = data && data.live === isLive ? data.grains : [];
      lastCount.current = grains.length / 2;
      const s = screenPx(ctx);
      ctx.fillStyle = vizPalette().marker;
      for (let i = 0; i + 1 < grains.length; i += 2) {
        const level = clamp(grains[i + 1], 0, 1);
        if (level <= 0.01) continue;
        const x = box.x + clamp(grains[i], 0, 1) * box.w;
        const y = cy + grainOffset(i / 2) * box.h * 0.32;
        ctx.globalAlpha = 0.3 + 0.7 * level;
        ctx.beginPath();
        ctx.arc(x, y, (1 + 2.2 * level) * s, 0, Math.PI * 2);
        ctx.fill();
      }
      ctx.globalAlpha = 1;
    },
    debug: () => lastCount.current,
  });

  const { invalidate } = slot;
  const { positionX, sprayLeft, sprayRight } = markers;
  useEffect(() => invalidate(), [invalidate, live, positionX, sprayLeft, sprayRight]);
}

// Spray band, Position line, Grain Size bar. Layout px.
function paintMarkers(ctx: CanvasRenderingContext2D, box: VizBox, m: Markers, grainBar: boolean): void {
  const sx = box.w / WAVEFORM_WIDTH;
  const p = vizPalette();
  ctx.fillStyle = p.markerSoft;
  ctx.globalAlpha = 0.2;
  ctx.fillRect(box.x + m.sprayLeft * sx, box.y, (m.sprayRight - m.sprayLeft) * sx, box.h);
  ctx.globalAlpha = 1;
  if (grainBar && m.grainRight > m.positionX) {
    ctx.fillStyle = p.markerSoft;
    ctx.fillRect(box.x + m.positionX * sx, box.y + box.h - 4, (m.grainRight - m.positionX) * sx, 2);
  }
  vizMarker(ctx, box, box.x + m.positionX * sx, { width: 1.5 });
}

function GranularVisualizer({
  nodeId,
  live,
  waveform,
  position,
  sprayMs,
  grainSizeMs,
}: {
  nodeId: number;
  live: boolean;
  // Sample mode only.
  waveform: SampleWaveformWindow | null;
  position: number;
  sprayMs: number;
  grainSizeMs: number;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const seconds = live ? LIVE_BUFFER_SECONDS : (waveform?.durationSeconds ?? 0);
  const markers = markersFor(position, sprayMs, grainSizeMs, seconds);
  useGrainSlot(canvasRef, nodeId, live, markers);

  const times = live
    ? ["now", ...[0.25, 0.5, 0.75, 1].map((t) => `-${formatSeconds(t * LIVE_BUFFER_SECONDS)}`)]
    : [0, 0.25, 0.5, 0.75, 1].map((t) => formatSeconds(t * seconds));

  // Canvas has no per-shape tooltips, so title follows.
  const onPointerMove = (e: PointerEvent<HTMLCanvasElement>) => {
    if (live) return;
    const f = pointerFraction(e);
    const x = f.x * WAVEFORM_WIDTH;
    const y = f.y * WAVEFORM_HEIGHT;
    const t =
      Math.abs(x - markers.positionX) <= 2
        ? `Position: ${Math.round(clamp(position, 0, 1) * 100)}%`
        : y >= WAVEFORM_HEIGHT - 6 && x >= markers.positionX && x <= markers.grainRight
          ? "Grain Size: one grain's length"
          : x >= markers.sprayLeft && x <= markers.sprayRight
            ? "Spray: grains start anywhere in this band"
            : "";
    if (e.currentTarget.title !== t) e.currentTarget.title = t;
  };

  return (
    <div>
      <VizCanvas
        ref={canvasRef}
        height={WAVEFORM_HEIGHT}
        hoverLabels={false}
        className="granular-node__waveform-svg"
        deps={[live, waveform, markers.positionX, markers.sprayLeft, markers.sprayRight, markers.grainRight]}
        onPointerMove={onPointerMove}
        draw={({ ctx, box }) => {
          vizZeroLine(ctx, box, box.y + box.h / 2);
          if (live || !waveform) return;
          vizWaveform(ctx, box, waveform.minPeaks, waveform.maxPeaks, { margin: WAVEFORM_MARGIN });
          paintMarkers(ctx, box, markers, true);
        }}
      />
      <WaveformTimes labels={times} />
    </div>
  );
}

// Refetches peaks when `samplePath` changes.
function SampleWaveform(props: { nodeId: number; samplePath: string; position: number; sprayMs: number; grainSizeMs: number }) {
  const waveform = useSampleWaveform(props.samplePath);
  if (waveform === null || waveform === "error") {
    return <SampleWaveformStatus state={waveform} height={WAVEFORM_HEIGHT} />;
  }

  return <GranularVisualizer {...props} live={false} waveform={waveform} />;
}

type TabId = "texture" | "env" | "out";

// Session-only, like Drum Synth's tabs.
const openTabs = new Map<number, TabId>();

function GranularNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const sourceParam = byId(SOURCE_PARAM_ID);
  const positionParam = byId(POSITION_PARAM_ID);
  const sprayParam = byId(SPRAY_PARAM_ID);
  const grainSizeParam = byId(GRAIN_SIZE_PARAM_ID);
  const windowParam = byId(WINDOW_PARAM_ID);
  const droneParam = byId(DRONE_PARAM_ID);

  const live = Math.round(sourceParam?.value ?? 0) === LIVE_SOURCE_INDEX;
  const position = positionParam?.value ?? 0;
  const sprayMs = sprayParam?.value ?? 0;
  const grainSizeMs = grainSizeParam?.value ?? 0;

  const [tab, setTab] = useState<TabId>(() => openTabs.get(nodeId) ?? "texture");
  const chooseTab = (next: TabId) => {
    openTabs.set(nodeId, next);
    setTab(next);
  };
  const marks = useTabMarks(nodeId, data.params, [
    [PITCH_PARAM_ID, PITCH_SPREAD_PARAM_ID, PAN_SPREAD_PARAM_ID, REVERSE_PARAM_ID],
    [ATTACK_PARAM_ID, DECAY_PARAM_ID, SUSTAIN_PARAM_ID, RELEASE_PARAM_ID],
    [GAIN_PARAM_ID, DRONE_PARAM_ID],
  ]);

  const knob = (paramId: number) => {
    const p = byId(paramId);
    if (!p) return null;
    return (
      <ParamKnob
        nodeId={nodeId}
        paramId={p.id}
        name={p.name}
        value={p.value}
        rangeStart={p.rangeStart}
        rangeEnd={p.rangeEnd}
        resetValue={p.resetValue}
        stepped={p.stepped}
        logarithmic={p.logarithmic}
        mappedControlPort={p.mappedControlPort}
        kind={data.kind}
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
      />
    );
  };

  return (
    <div className={`granular-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Granular" />
      </div>

      <div className="node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="tabbed-node__body tabbed-node__body--wide node-box__params">
        <div className="tabbed-node__side">
          {sourceParam && (
            <ParamChips nodeId={nodeId} param={sourceParam} options={SOURCE_CHOICES} look="segment-fill" />
          )}

          {/* Loading rebuilds the node, so hidden in Overview. */}
          {!live && !isOverview && (
            <SamplePicker nodeId={nodeId} samplePath={data.samplePath} sampleFileName={data.sampleFileName} />
          )}

          {live ? (
            <GranularVisualizer
              nodeId={nodeId}
              live
              waveform={null}
              position={position}
              sprayMs={sprayMs}
              grainSizeMs={grainSizeMs}
            />
          ) : data.samplePath ? (
            <SampleWaveform
              nodeId={nodeId}
              samplePath={data.samplePath}
              position={position}
              sprayMs={sprayMs}
              grainSizeMs={grainSizeMs}
            />
          ) : (
            <WaveformPlaceholder height={WAVEFORM_HEIGHT}>No sample loaded</WaveformPlaceholder>
          )}

          {windowParam && <ParamChips nodeId={nodeId} param={windowParam} options={WINDOW_OPTIONS} look="segment" />}
        </div>

        <div className="tabbed-node__main">
          <div className="param-grid">
            {knob(POSITION_PARAM_ID)}
            {knob(SPRAY_PARAM_ID)}
            {knob(GRAIN_SIZE_PARAM_ID)}
            {knob(DENSITY_PARAM_ID)}
          </div>

          <TabStrip
            size="node"
            tabs={[
              { id: "texture", label: "Texture", title: "Pitch, spread and reverse", mark: marks[0] },
              { id: "env", label: "Env", title: "Amp envelope", mark: marks[1] },
              { id: "out", label: "Out", title: "Gain and drone", mark: marks[2] },
            ]}
            value={tab}
            onChange={chooseTab}
          />
          <div key={tab} className="tabbed-node__panel tabbed-node__panel--short param-grid" role="tabpanel">
            {tab === "texture" && (
              <>
                {knob(PITCH_PARAM_ID)}
                {knob(PITCH_SPREAD_PARAM_ID)}
                {knob(PAN_SPREAD_PARAM_ID)}
                {knob(REVERSE_PARAM_ID)}              </>
            )}
            {tab === "env" && (
              <>
                {knob(ATTACK_PARAM_ID)}
                {knob(DECAY_PARAM_ID)}
                {knob(SUSTAIN_PARAM_ID)}
                {knob(RELEASE_PARAM_ID)}
              </>
            )}
            {tab === "out" && (
              <>
                {knob(GAIN_PARAM_ID)}
                {droneParam && (
                  <ParamSwitch nodeId={nodeId} param={droneParam} title="Play grains at the root pitch with no MIDI" />
                )}
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}

export const GranularNode = memo(GranularNodeImpl);
