/**
 * Reverb node on the tabbed shell, see nodes.css.
 * Mode chips, synced Pre-Delay, tail visualizer.
 * The tail is an illustration of backend formulas.
 * Time uses a square-root axis for early detail.
 * Tables mirror FdnReverb.cpp and EarlyReflections.h, hand-synced.
 */
import { memo, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { GroupExposeButton, NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamChips, ParamSwitch } from "@/nodes/ParamChips";
import { useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { NoteLengthMenu } from "@/lib/length/NoteLengthMenu";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, linePaths, vizCornerLabel, vizHLine, vizShape } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import { formatSeconds } from "@/lib/format";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

const ROOM_SIZE_ID = 1;
const DAMPING_ID = 2;
const MIX_ID = 3;
const WIDTH_ID = 4;
const PRE_DELAY_ID = 5;
const FREEZE_ID = 6;
const DECAY_ID = 7;
const LOW_CUT_ID = 8;
const HIGH_CUT_ID = 9;
const MODULATION_ID = 10;
const MODE_ID = 11;
const EARLY_ID = 12;
const BASS_DECAY_ID = 13;
const CROSSOVER_ID = 14;
const DIFFUSION_ID = 15;
const SYNC_ID = 16;
const DIVISION_ID = 17;
const NOTE_MOD_ID = 18;
const DUCK_ID = 19;
const DUCK_RELEASE_ID = 20;
const SHIMMER_ID = 21;
const INTERVAL_ID = 22;

// FdnReverb::Mode order.
const MODE_OPTIONS = [
  { label: "Room", title: "Room: short and close, clear first reflections" },
  { label: "Chamber", title: "Chamber: a warm mid-sized space" },
  { label: "Hall", title: "Hall: large and smooth, the classic reverb" },
  { label: "Plate", title: "Plate: dense and bright, almost no reflections" },
  { label: "Ambient", title: "Ambient: very long, slow movement" },
] as const;

// EarlyReflections.h spans at Size 1, tap table.
const ER_SPAN_MS = [40, 60, 90, 15, 120];
const ER_POSITION = [0.05, 0.11, 0.17, 0.26, 0.33, 0.42, 0.51, 0.63, 0.77, 0.92];
const ER_GAIN = [1.0, 0.85, 0.75, 0.66, 0.58, 0.52, 0.44, 0.38, 0.3, 0.24];

// ReverbProcessor.cpp synced Pre-Delay table.
const BEATS_PER_DIVISION = [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64];
const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];
const MAX_SYNCED_PRE_DELAY_MS = 500;

// FdnReverb.cpp: Damping 1 decays highs ten times faster.
const MAX_DAMPING_RATIO = 0.9;

const DUCK_RANGE_DB = 24;

type TabId = "space" | "tone" | "bass" | "duck" | "motion";

const TABS: readonly { id: TabId; label: string; title: string; params: readonly number[] }[] = [
  { id: "space", label: "Space", title: "Pre-delay, early reflections and width", params: [SYNC_ID, PRE_DELAY_ID, DIVISION_ID, NOTE_MOD_ID, EARLY_ID, WIDTH_ID] },
  { id: "tone", label: "Tone", title: "Cuts, damping and diffusion", params: [LOW_CUT_ID, HIGH_CUT_ID, DAMPING_ID, DIFFUSION_ID] },
  { id: "bass", label: "Bass", title: "Low band decay", params: [BASS_DECAY_ID, CROSSOVER_ID] },
  { id: "duck", label: "Duck", title: "Duck the tail under the input", params: [DUCK_ID, DUCK_RELEASE_ID] },
  { id: "motion", label: "Motion", title: "Modulation and shimmer", params: [MODULATION_ID, SHIMMER_ID, INTERVAL_ID] },
];
const TAB_PARAMS = TABS.map((t) => t.params);

// Session-only, like the other tabbed nodes.
const openTabs = new Map<number, TabId>();

export function resolveSyncedPreDelayMs(division: number, noteMod: number, bpm: number): number {
  const beats = (BEATS_PER_DIVISION[Math.round(division)] ?? 0.25) * (NOTE_MOD_MULTIPLIER[Math.round(noteMod)] ?? 1);
  return Math.min(MAX_SYNCED_PRE_DELAY_MS, Math.max(0, beats * (60000 / Math.max(1, bpm))));
}

interface TailShape {
  mode: number;
  size: number;
  decay: number;
  damping: number;
  bass: number;
  preDelayMs: number;
  early: number;
  freeze: boolean;
}

const FLOOR_DB = -60;
const TIME_WARP = 0.5;

// Pre-delay, reflections, then low and high bands.
function TailVisualizer({ shape }: { shape: TailShape }) {
  const { mode, size, decay, damping, bass, preDelayMs, early, freeze } = shape;
  const pre = preDelayMs / 1000;
  const lowRt = freeze ? Infinity : decay * bass;
  const highRt = freeze ? Infinity : decay * (1 - MAX_DAMPING_RATIO * damping);
  const erSpan = (ER_SPAN_MS[mode] ?? 90) * (0.3 + 0.7 * size) / 1000;
  const span = pre + Math.max(0.3, freeze ? decay : decay * Math.max(1, bass)) * 1.05;

  return (
    <VizCanvas
      height={VIZ_HEIGHT.standard}
      className="reverb-node__visualizer"
      deps={[mode, size, decay, damping, bass, preDelayMs, early, freeze]}
      draw={({ ctx, box, hover }) => {
        const px = devicePx(ctx);
        const x = (t: number) => box.x + Math.pow(Math.max(0, t) / span, TIME_WARP) * box.w;
        const y = (db: number) => box.y + 2 + (Math.min(0, db) / FLOOR_DB) * (box.h - 4);
        const bottom = box.y + box.h;
        vizHLine(ctx, box, y(-20));
        vizHLine(ctx, box, y(-40));

        // The tank starts as first lines return.
        const t0 = pre + erSpan * 0.4;
        const band = (rt: number) => {
          const steps = 96;
          const xy: number[] = [];
          for (let i = 0; i <= steps; i++) {
            // Even on the warped axis, keeping curves smooth.
            const t = t0 + (span - t0) * Math.pow(i / steps, 1 / TIME_WARP);
            const db = rt === Infinity ? -6 : -6 - (60 * (t - t0)) / rt;
            xy.push(x(t), y(Math.max(FLOOR_DB, db)));
          }
          return linePaths(xy, bottom);
        };
        vizShape(ctx, "audio", band(lowRt), { fillAlpha: 0.2, edgeAlpha: 0.5 });
        vizShape(ctx, "audio", band(highRt));

        if (early > 0) {
          const barW = Math.max(px, Math.round(1.5 / px) * px);
          ER_POSITION.forEach((p, i) => {
            const t = pre + p * erSpan;
            const level = early * ER_GAIN[i];
            const h = (box.h - 4) * (0.2 + 0.7 * level);
            ctx.fillStyle = vizColor("audio", 0.35 + 0.6 * level);
            ctx.fillRect(Math.round(x(t) / px) * px, bottom - h, barW, h);
          });
        }

        // Labels a held tail without hovering.
        if (freeze) vizCornerLabel(ctx, box, "Freeze", "tr");
        if (!hover) return;
        if (!freeze) vizCornerLabel(ctx, box, `RT60 ${formatSeconds(decay)}`, "tr");
        vizCornerLabel(ctx, box, formatSeconds(span), "br");
        if (pre > 0.005) vizCornerLabel(ctx, box, `${Math.round(preDelayMs)} ms`, "bl");
      }}
    />
  );
}

// Duck reduction bar, painted on the live overlay.
function DuckMeter({ nodeId }: { nodeId: number }) {
  const trackRef = useRef<HTMLDivElement>(null);
  const last = useRef(0);
  useLiveSlot({
    kind: "reverb.duck",
    sources: [{ channel: "compressorGainReduction", key: nodeId }],
    parts: () => [trackRef.current],
    draw(ctx, [track]) {
      const db = liveStore.get("compressorGainReduction", nodeId) ?? 0;
      last.current = db;
      if (track.w <= 0) return;
      ctx.fillStyle = tokenColor("amber-400");
      ctx.fillRect(track.x, track.y, track.w * Math.min(1, Math.max(0, db / DUCK_RANGE_DB)), track.h);
    },
    debug: () => last.current,
  });
  return (
    <div
      ref={trackRef}
      className="reverb-node__duck-track"
      onPointerEnter={(e) => {
        e.currentTarget.title = `${(liveStore.get("compressorGainReduction", nodeId) ?? 0).toFixed(1)} dB ducked`;
      }}
    />
  );
}

function ReverbNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const tempo = useGraphStore((s) => s.tempo);
  const canExposeToGroup = data.parentGroupId !== 0;
  const [tab, setTab] = useState<TabId>(() => openTabs.get(nodeId) ?? "space");
  const chooseTab = (next: TabId) => {
    openTabs.set(nodeId, next);
    setTab(next);
  };
  const marks = useTabMarks(nodeId, data.params, TAB_PARAMS);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const value = (paramId: number, fallback: number) => byId(paramId)?.value ?? fallback;

  const synced = value(SYNC_ID, 0) >= 0.5;
  const frozen = value(FREEZE_ID, 0) >= 0.5;
  const preDelayMs = synced
    ? resolveSyncedPreDelayMs(value(DIVISION_ID, 1), value(NOTE_MOD_ID, 0), tempo)
    : value(PRE_DELAY_ID, 0);

  const knob = (paramId: number, extra?: { disabled?: boolean }) => {
    const p = byId(paramId);
    return (
      p && (
        <ParamKnob
          key={p.id}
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
          kind="reverb"
          exposedToGroup={p.exposedToGroup}
          canExposeToGroup={canExposeToGroup}
          disabled={extra?.disabled}
        />
      )
    );
  };

  // Synced, a note length; resolved time below.
  const divisionParam = byId(DIVISION_ID);
  const noteModParam = byId(NOTE_MOD_ID);
  const preDelayCell =
    synced && divisionParam && noteModParam ? (
      <ParamCell
        key="time"
        name="Pre-Delay"
        value={`${Math.round(preDelayMs)} ms${preDelayMs >= MAX_SYNCED_PRE_DELAY_MS ? " max" : ""}`}
        corner={
          canExposeToGroup ? (
            <GroupExposeButton
              nodeId={nodeId}
              paramId={divisionParam.id}
              exposedToGroup={!!divisionParam.exposedToGroup}
              className={`device-node__param-corner device-node__param-corner--left${divisionParam.exposedToGroup ? " device-node__param-corner--on" : ""}`}
            />
          ) : undefined
        }
      >
        <NoteLengthMenu
          divisionIndex={Math.round(divisionParam.value)}
          onDivisionChange={(v) => void commitParam(nodeId, divisionParam.id, v)}
          modIndex={Math.round(noteModParam.value)}
          onModChange={(v) => void commitParam(nodeId, noteModParam.id, v)}
        />
      </ParamCell>
    ) : (
      knob(PRE_DELAY_ID)
    );

  const syncParam = byId(SYNC_ID);
  const modeParam = byId(MODE_ID);
  const duckOn = value(DUCK_ID, 0) > 0;

  return (
    <div className={`reverb-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="reverb-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Reverb" />
      </div>

      <div className="reverb-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="tabbed-node__body tabbed-node__body--wide node-box__params">
        <div className="tabbed-node__side">
          {modeParam && <ParamChips nodeId={nodeId} param={modeParam} options={MODE_OPTIONS} look="segment-fill" />}
          <TailVisualizer
            shape={{
              mode: Math.round(value(MODE_ID, 2)),
              size: value(ROOM_SIZE_ID, 0.5),
              decay: value(DECAY_ID, 2.5),
              damping: value(DAMPING_ID, 0.5),
              bass: value(BASS_DECAY_ID, 1),
              preDelayMs,
              early: value(EARLY_ID, 0),
              freeze: frozen,
            }}
          />
        </div>

        <div className="tabbed-node__main">
          <div className="param-grid">
            {knob(ROOM_SIZE_ID)}
            {knob(DECAY_ID)}
            {knob(MIX_ID)}
            {knob(FREEZE_ID)}
          </div>
          <TabStrip size="node" tabs={TABS.map((t, i) => ({ ...t, mark: marks[i] }))} value={tab} onChange={chooseTab} />
          {/* Keyed so knob state never leaks between tabs. */}
          <div key={tab} className="tabbed-node__panel tabbed-node__panel--short param-grid" role="tabpanel">
            {tab === "space" && (
              <>
                {syncParam && <ParamSwitch nodeId={nodeId} param={syncParam} title="Lock Pre-Delay to the tempo" />}
                {preDelayCell}
                {knob(EARLY_ID)}
                {knob(WIDTH_ID)}
              </>
            )}
            {tab === "tone" && (
              <>
                {knob(LOW_CUT_ID)}
                {knob(HIGH_CUT_ID)}
                {knob(DAMPING_ID)}
                {knob(DIFFUSION_ID)}
              </>
            )}
            {tab === "bass" && (
              <>
                {knob(BASS_DECAY_ID)}
                {knob(CROSSOVER_ID, { disabled: value(BASS_DECAY_ID, 1) === 1 })}
              </>
            )}
            {tab === "duck" && (
              <>
                {knob(DUCK_ID)}
                {knob(DUCK_RELEASE_ID, { disabled: !duckOn })}
                <ParamCell name="Ducked">
                  <DuckMeter nodeId={nodeId} />
                </ParamCell>
              </>
            )}
            {tab === "motion" && (
              <>
                {knob(MODULATION_ID)}
                {knob(SHIMMER_ID)}
                {knob(INTERVAL_ID, { disabled: value(SHIMMER_ID, 0) <= 0 })}
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}

export const ReverbNode = memo(ReverbNodeImpl);
