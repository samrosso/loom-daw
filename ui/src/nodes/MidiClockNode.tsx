/**
 * MIDI Clock: an internal pulse generator, one note per pulse on MIDI Out.
 * See Source/Nodes/MidiClockProcessor.h. Bespoke rather than DeviceNode for
 * two things: the pulse LED in the header, and Rate swapping shape with
 * Sync (an ms ParamKnob, or the shared SyncLengthRow), same as LfoNode.tsx.
 *
 * The LED is a live overlay slot reading the midiClockLeds channel, so a
 * pulse never re-renders React. Param ids are MidiClockProcessor.h's own,
 * hand-synced (AGENTS.md's types.ts gotcha).
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { glow, noGlow, tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const SYNC_PARAM_ID = 1;
const RATE_MS_PARAM_ID = 2;
const RATE_BEATS_PARAM_ID = 3;
const GATE_PARAM_ID = 4;
const PITCH_PARAM_ID = 5;
const VELOCITY_PARAM_ID = 6;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function PulseLed({ nodeId }: { nodeId: number }) {
  const ref = useRef<HTMLDivElement>(null);
  const lastLit = useRef<boolean | null>(null);
  const isLit = () => (liveStore.get("midiClockLeds", nodeId) ?? 0) > 0;

  useLiveSlot({
    kind: "midiClock.led",
    sources: [{ channel: "midiClockLeds", key: nodeId }],
    parts: () => [ref.current],
    bleed: 6,
    shouldDraw: () => isLit() !== lastLit.current,
    draw(ctx, [led]) {
      const lit = isLit();
      lastLit.current = lit;
      if (led.w <= 0) return;
      const cx = led.x + led.w / 2;
      const cy = led.y + led.h / 2;
      const r = led.w / 2;
      if (lit) {
        ctx.fillStyle = PORT_COLORS.midi;
        glow(ctx, PORT_COLORS.midi, 5);
        ctx.beginPath();
        ctx.arc(cx, cy, r, 0, Math.PI * 2);
        ctx.fill();
        noGlow(ctx);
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
    },
    debug: () => ({ lit: isLit() }),
  });

  return <div ref={ref} className="midi-clock-node__led" title="Lights on every clock pulse" />;
}

function MidiClockNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const syncParam = byId(SYNC_PARAM_ID);
  const rateMsParam = byId(RATE_MS_PARAM_ID);
  const rateBeatsParam = byId(RATE_BEATS_PARAM_ID);
  const synced = (syncParam?.value ?? 1) >= 0.5;

  const knob = (p: ParamDescriptor | undefined) =>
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
        kind="midiClock"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`device-node midi-clock-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="device-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Clock" />
        <PulseLed nodeId={nodeId} />
      </div>

      <div className="device-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="device-node__params node-box__params">
        {knob(syncParam)}
        {/* Rate: one slot, two shapes, never both. See MidiClockTraits.cpp. */}
        {!synced && knob(rateMsParam)}
        {synced && rateBeatsParam && (
          <SyncLengthRow nodeId={nodeId} param={rateBeatsParam} canExposeToGroup={canExposeToGroup} />
        )}
        {knob(byId(GATE_PARAM_ID))}
        {knob(byId(PITCH_PARAM_ID))}
        {knob(byId(VELOCITY_PARAM_ID))}
      </div>
    </div>
  );
}

export const MidiClockNode = memo(MidiClockNodeImpl);
