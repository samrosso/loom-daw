/**
 * MIDI to Control: MIDI In, five Control outs (Pitch, Velocity, CC,
 * Aftertouch, Bend). See Source/Nodes/MidiToControlProcessor.h. Bespoke
 * rather than DeviceNode for one thing: a live value bar beside each output.
 *
 * The bars are one live overlay slot reading the midiToControlValues channel,
 * so a tick never re-renders React or touches the DOM. Bend is bipolar and
 * fills from the centre; the rest fill from the left. Param ids are
 * MidiToControlProcessor.h's own, hand-synced (AGENTS.md's types.ts gotcha).
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { PORT_COLORS } from "@/lib/portColors";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor } from "@/types";

const CC_NUMBER_PARAM_ID = 1;
const LOW_NOTE_PARAM_ID = 2;
const HIGH_NOTE_PARAM_ID = 3;
const SMOOTH_PARAM_ID = 4;
const QUALITY_PARAM_ID = 500;

// MidiToControlProcessor::portIdFor: Pitch is port 2, Bend port 6.
const FIRST_OUT_PORT_ID = 2;
const BEND_PORT_ID = 6;
const OUTPUT_COUNT = 5;

function ValueBars({ nodeId, bars }: { nodeId: number; bars: React.RefObject<(HTMLDivElement | null)[]> }) {
  const lastDrawn = useRef<number[] | undefined>(undefined);
  const values = () => liveStore.get("midiToControlValues", nodeId);

  useLiveSlot({
    kind: "midiToControl.bars",
    sources: [{ channel: "midiToControlValues", key: nodeId }],
    parts: () => bars.current ?? [],
    shouldDraw: () => values() !== lastDrawn.current,
    draw(ctx, parts) {
      const v = values();
      lastDrawn.current = v;
      ctx.fillStyle = PORT_COLORS.control;
      for (let i = 0; i < parts.length; i++) {
        const part = parts[i];
        const value = v?.[i] ?? 0;
        if (part.w <= 0 || value === 0) continue;
        if (i === BEND_PORT_ID - FIRST_OUT_PORT_ID) {
          const mid = part.x + part.w / 2;
          const span = (Math.max(-1, Math.min(1, value)) * part.w) / 2;
          ctx.fillRect(Math.min(mid, mid + span), part.y, Math.abs(span), part.h);
        } else {
          ctx.fillRect(part.x, part.y, part.w * Math.max(0, Math.min(1, value)), part.h);
        }
      }
    },
    debug: () => values(),
  });

  return null;
}

function MidiToControlNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const canExposeToGroup = data.parentGroupId !== 0;
  const barRefs = useRef<(HTMLDivElement | null)[]>(new Array(OUTPUT_COUNT).fill(null));

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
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
        kind="midiToControl"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`device-node midi-to-control-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="device-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI to Control" />
      </div>

      <div className="device-node__ports node-box__ports midi-to-control-node__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div className={isOverview ? undefined : "midi-to-control-node__outs"}>
          {outputs.map((p) => {
            // The Overview drops port rows (PortRow returns null there), so
            // a bar with no port beside it would be an orphan track.
            if (isOverview) return <PortRow key={p.id} port={p} id={String(p.id)} />;
            const index = p.id - FIRST_OUT_PORT_ID;
            return (
              <div key={p.id} className="midi-to-control-node__out-row">
                <div
                  ref={(el) => {
                    if (index >= 0 && index < OUTPUT_COUNT) barRefs.current[index] = el;
                  }}
                  className={`midi-to-control-node__bar ${p.id === BEND_PORT_ID ? "midi-to-control-node__bar--bipolar" : ""}`}
                />
                <PortRow port={p} id={String(p.id)} />
              </div>
            );
          })}
        </div>
      </div>
      <ValueBars nodeId={nodeId} bars={barRefs} />

      {/* Pitch's range on one row with Smooth; the CC select takes two
          columns (its labels are long), Quality last as on every modulator. */}
      <div className="device-node__params node-box__params">
        {knob(byId(LOW_NOTE_PARAM_ID))}
        {knob(byId(HIGH_NOTE_PARAM_ID))}
        {knob(byId(SMOOTH_PARAM_ID))}
        {knob(byId(CC_NUMBER_PARAM_ID))}
        {knob(byId(QUALITY_PARAM_ID))}
      </div>
    </div>
  );
}

export const MidiToControlNode = memo(MidiToControlNodeImpl);
