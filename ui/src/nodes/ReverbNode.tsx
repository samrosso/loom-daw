/**
 * The Reverb node: bespoke rather than DeviceNode's generic path, because
 * Mode is a chip row, Sync swaps Pre-Delay for a note length, and the tail
 * gets a visualizer.
 *
 * The Tail visualizer is an illustration, held to the same bar as
 * DelayNode.tsx's echo diagram: it mirrors the backend's formulas (the
 * RT60 of each band, the early reflection tap table and span, the synced
 * Pre-Delay) rather than replaying the DSP. Low band at the Bass Decay
 * RT60, high band at Decay times the Damping ratio, both on a dB scale
 * down to -60. Freeze draws both flat. Time runs on a square-root axis, so
 * the first 100 ms (pre-delay, reflections) get room next to a long tail.
 *
 * Param ids are Source/Nodes/ReverbProcessor.h's constexpr ids and the
 * tables below mirror Reverb/FdnReverb.cpp and Reverb/EarlyReflections.h,
 * hand-synced (no shared schema, see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import {
  CollapsibleParamGroup,
  GroupExposeButton,
  NodeTitle,
  ParamCell,
  ParamGroup,
  ParamGroupToggle,
  ParamKnob,
  PortRow,
  pairGroups,
} from "@/nodes/DeviceNode";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { NoteLengthMenu } from "@/lib/length/NoteLengthMenu";
import { chipButtonClass } from "@/lib/buttonStyles";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, linePaths, vizCornerLabel, vizHLine, vizShape } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import { formatSeconds } from "@/lib/format";
import type { ParamDescriptor, PortDescriptor } from "@/types";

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

// FdnReverb::Mode's declaration order.
const MODES = ["Room", "Chamber", "Hall", "Plate", "Ambient"] as const;
const MODE_TITLES = [
  "Room: short and close, clear first reflections",
  "Chamber: a warm mid-sized space",
  "Hall: large and smooth, the classic reverb",
  "Plate: dense and bright, almost no reflections",
  "Ambient: very long, slow movement",
];

// EarlyReflections.h: span per mode at Size 1, then the shared tap table.
const ER_SPAN_MS = [40, 60, 90, 15, 120];
const ER_POSITION = [0.05, 0.11, 0.17, 0.26, 0.33, 0.42, 0.51, 0.63, 0.77, 0.92];
const ER_GAIN = [1.0, 0.85, 0.75, 0.66, 0.58, 0.52, 0.44, 0.38, 0.3, 0.24];

// ReverbProcessor.cpp's synced Pre-Delay, same table as the Delay node's.
const BEATS_PER_DIVISION = [0.125, 0.25, 0.5, 1, 2, 4, 8, 16, 32, 64];
const NOTE_MOD_MULTIPLIER = [1, 1.5, 2 / 3];
const MAX_SYNCED_PRE_DELAY_MS = 500;

// FdnReverb.cpp: Damping 1 decays the highs ten times faster.
const MAX_DAMPING_RATIO = 0.9;

const DUCK_RANGE_DB = 24;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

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

// Energy decay of the tail on a dB axis: pre-delay gap, early reflection
// taps, then the low and high bands each at their own RT60.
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

        // The tank output starts about where the first lines return.
        const t0 = pre + erSpan * 0.4;
        const band = (rt: number) => {
          const steps = 96;
          const xy: number[] = [];
          for (let i = 0; i <= steps; i++) {
            // Steps even on the warped axis, so the curve stays smooth.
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

        // A held tail says so without hovering.
        if (freeze) vizCornerLabel(ctx, box, "Freeze", "tr");
        if (!hover) return;
        if (!freeze) vizCornerLabel(ctx, box, `RT60 ${formatSeconds(decay)}`, "tr");
        vizCornerLabel(ctx, box, formatSeconds(span), "br");
        if (pre > 0.005) vizCornerLabel(ctx, box, `${Math.round(preDelayMs)} ms`, "bl");
      }}
    />
  );
}

// Duck reduction on the shared gain-reduction channel, as a thin bar in
// the Duck group's title. Painted on the live overlay.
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

function ModeChips({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  const current = Math.round(param.value);
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="param-chips reverb-node__modes">
      {MODES.map((label, i) => (
        <button
          key={label}
          type="button"
          title={MODE_TITLES[i]}
          aria-pressed={current === i}
          onClick={() => {
            if (current === i) return;
            const graph = useGraphStore.getState();
            graph.setParamValueLive(nodeId, param.id, i);
            void graph.setParamValue(nodeId, param.id, i);
          }}
          className={chipButtonClass(current === i ? "selected" : "neutral")}
        >
          {label}
        </button>
      ))}
    </MidiLearnMenu>
  );
}

function ReverbNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const tempo = useGraphStore((s) => s.tempo);
  const canExposeToGroup = data.parentGroupId !== 0;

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

  const commitParam = (paramId: number, v: number) => {
    const graph = useGraphStore.getState();
    graph.setParamValueLive(nodeId, paramId, v);
    void graph.setParamValue(nodeId, paramId, v);
  };

  // Pre-Delay: a knob, or synced a note length in the same cell. The
  // resolved time shows under it, capped at the synced maximum.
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
          onDivisionChange={(v) => commitParam(divisionParam.id, v)}
          modIndex={Math.round(noteModParam.value)}
          onModChange={(v) => commitParam(noteModParam.id, v)}
        />
      </ParamCell>
    ) : (
      knob(PRE_DELAY_ID)
    );

  const syncParam = byId(SYNC_ID);
  const freezeParam = byId(FREEZE_ID);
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

      <div className="reverb-node__top node-box__params">
        {modeParam && <ModeChips nodeId={nodeId} param={modeParam} />}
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

      <div className="reverb-node__params node-box__params">
        {pairGroups([
          <ParamGroup
            key="space"
            title="Space"
            extra={syncParam && <ParamGroupToggle nodeId={nodeId} param={syncParam} label="Sync" />}
          >
            {knob(ROOM_SIZE_ID)}
            {knob(DECAY_ID)}
            {preDelayCell}
            {knob(EARLY_ID)}
          </ParamGroup>,
          <ParamGroup key="tone" title="Tone">
            {knob(LOW_CUT_ID)}
            {knob(HIGH_CUT_ID)}
            {knob(DAMPING_ID)}
            {knob(DIFFUSION_ID)}
          </ParamGroup>,
          <ParamGroup key="bass" title="Bass">
            {knob(BASS_DECAY_ID)}
            {knob(CROSSOVER_ID, { disabled: value(BASS_DECAY_ID, 1) === 1 })}
          </ParamGroup>,
          <ParamGroup key="duck" title="Duck" extra={<DuckMeter nodeId={nodeId} />}>
            {knob(DUCK_ID)}
            {knob(DUCK_RELEASE_ID, { disabled: !duckOn })}
          </ParamGroup>,
          <CollapsibleParamGroup key="motion" nodeId={nodeId} title="Motion">
            {knob(MODULATION_ID)}
            {knob(SHIMMER_ID)}
            {knob(INTERVAL_ID, { disabled: value(SHIMMER_ID, 0) <= 0 })}
          </CollapsibleParamGroup>,
          <ParamGroup
            key="output"
            title="Output"
            extra={freezeParam && <ParamGroupToggle nodeId={nodeId} param={freezeParam} label="Freeze" />}
          >
            {knob(WIDTH_ID)}
            {knob(MIX_ID)}
          </ParamGroup>,
        ])}
      </div>
    </div>
  );
}

export const ReverbNode = memo(ReverbNodeImpl);
