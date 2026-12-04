/**
 * Arpeggiator - MIDI in, one note per step out. See Source/Nodes/
 * ArpeggiatorProcessor.h. Every setting is an ordinary param: Mode, Rate,
 * Feel, Octaves and Latch as chip rows (each a plain committed setParam,
 * right-click for MIDI Learn), Gate and Swing as the shared ParamKnob so
 * they keep modulation and automation.
 *
 * The step strip at the top is a live overlay slot: one cell per held note
 * (backend order, ascending or press order), the cell the last step played
 * lit in the MIDI port color, and one pip per octave. It reads the
 * arpeggiatorStates live channel and never touches the DOM per step.
 */
import { memo, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { pitchName } from "@/nodes/pianoRollShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder, textStyleOf, tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import {
  DISPLAY_CHORD,
  FEEL_LABELS,
  FEEL_PARAM_ID,
  GATE_PARAM_ID,
  LATCH_PARAM_ID,
  MIN_OCTAVES,
  MODE_LABELS,
  MODE_PARAM_ID,
  MODE_SHORT_LABELS,
  OCTAVE_LABELS,
  OCTAVES_PARAM_ID,
  RATE_LABELS,
  RATE_PARAM_ID,
  SWING_PARAM_ID,
} from "@/nodes/arpeggiatorShared";
import type { ParamDescriptor, PortDescriptor } from "@/types";

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function commitParam(nodeId: number, paramId: number, v: number) {
  const graph = useGraphStore.getState();
  graph.setParamValueLive(nodeId, paramId, v);
  void graph.setParamValue(nodeId, paramId, v);
}

// A stepped param as a row of chips; option i writes value `offset + i`.
function ChipChoice({
  nodeId,
  param,
  labels,
  titles,
  offset = 0,
  className,
}: {
  nodeId: number;
  param: ParamDescriptor;
  labels: readonly string[];
  titles?: readonly string[];
  offset?: number;
  className?: string;
}) {
  const current = Math.round(param.value) - offset;
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className={`param-chips${className ? ` ${className}` : ""}`}>
      {labels.map((label, i) => (
        <button
          key={label}
          type="button"
          title={titles?.[i] ?? label}
          aria-pressed={current === i}
          onClick={() => current !== i && commitParam(nodeId, param.id, i + offset)}
          className={chipButtonClass(current === i ? "selected" : "neutral")}
        >
          {label}
        </button>
      ))}
    </MidiLearnMenu>
  );
}

const CELL_MAX_WIDTH = 30;
const CELL_GAP = 2;
const PIP_SIZE = 4;

function StepStrip({ nodeId, octaves }: { nodeId: number; octaves: number }) {
  const ref = useRef<HTMLDivElement>(null);
  const lastKey = useRef("");

  const keyOf = () => {
    const s = liveStore.get("arpeggiatorStates", nodeId);
    return s ? `${s.pitches.join(",")}|${s.step}|${s.octave}|${octaves}` : `|${octaves}`;
  };

  useLiveSlot({
    kind: "arpeggiator.steps",
    sources: [{ channel: "arpeggiatorStates", key: nodeId }],
    parts: () => [ref.current],
    shouldDraw: () => keyOf() !== lastKey.current,
    draw(ctx, [part]) {
      lastKey.current = keyOf();
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0 || part.el === null) return;

      const state = liveStore.get("arpeggiatorStates", nodeId);
      const text = textStyleOf(part.el);
      ctx.font = text.font;
      ctx.textBaseline = "middle";
      ctx.textAlign = "center";

      const pitches = state?.pitches ?? [];
      if (pitches.length === 0) {
        ctx.fillStyle = tokenColor("neutral-500");
        ctx.fillText("Hold notes", box.x + box.w / 2, box.y + box.h / 2);
        return;
      }

      // Octave pips along the right edge, the playing octave lit.
      const pipColumn = PIP_SIZE + 4;
      const pipX = box.x + box.w - PIP_SIZE - 2;
      const pipSpan = octaves * PIP_SIZE + (octaves - 1) * 2;
      const pipTop = box.y + (box.h - pipSpan) / 2;
      for (let o = 0; o < octaves; o++) {
        // Highest octave on top, like a keyboard read bottom-up.
        const y = pipTop + (octaves - 1 - o) * (PIP_SIZE + 2);
        ctx.fillStyle = state && state.step !== -1 && state.octave === o ? PORT_COLORS.midi : tokenColor("neutral-700");
        ctx.fillRect(pipX, y, PIP_SIZE, PIP_SIZE);
      }

      const cellsW = box.w - pipColumn - 4;
      const n = pitches.length;
      const cellW = Math.min(CELL_MAX_WIDTH, (cellsW - CELL_GAP * (n - 1)) / n);
      const cellH = box.h - 6;
      const y = box.y + 3;
      const idle = tokenColor("neutral-800");
      const label = tokenColor("neutral-300");
      const litLabel = tokenColor("neutral-950");
      for (let i = 0; i < n; i++) {
        const x = box.x + 3 + i * (cellW + CELL_GAP);
        const lit = state !== undefined && (state.step === i || state.step === DISPLAY_CHORD);
        ctx.fillStyle = lit ? PORT_COLORS.midi : idle;
        ctx.fillRect(x, y, cellW, cellH);
        // Names only where they fit; a crowded strip still shows the step.
        if (cellW >= 20) {
          ctx.fillStyle = lit ? litLabel : label;
          ctx.fillText(pitchName(pitches[i]), x + cellW / 2, y + cellH / 2);
        }
      }
    },
  });

  return <div ref={ref} className="arpeggiator-node__steps" />;
}

function ArpeggiatorNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const mode = byId(MODE_PARAM_ID);
  const rate = byId(RATE_PARAM_ID);
  const feel = byId(FEEL_PARAM_ID);
  const octaves = byId(OCTAVES_PARAM_ID);
  const latch = byId(LATCH_PARAM_ID);
  const knobs = [byId(GATE_PARAM_ID), byId(SWING_PARAM_ID)].filter((p): p is ParamDescriptor => p !== undefined);

  const octaveCount = Math.round(octaves?.value ?? MIN_OCTAVES);
  const latched = (latch?.value ?? 0) >= 0.5;

  return (
    <div className={`arpeggiator-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="arpeggiator-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Arpeggiator" />
      </div>

      <div className="arpeggiator-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="arpeggiator-node__body node-box__params">
        <StepStrip nodeId={nodeId} octaves={octaveCount} />

        {mode && (
          <ChipChoice
            nodeId={nodeId}
            param={mode}
            labels={MODE_SHORT_LABELS}
            titles={MODE_LABELS}
            className="arpeggiator-node__chips--mode"
          />
        )}

        {rate && <ChipChoice nodeId={nodeId} param={rate} labels={RATE_LABELS} />}

        <div className="arpeggiator-node__row">
          {feel && <ChipChoice nodeId={nodeId} param={feel} labels={FEEL_LABELS} />}
          {latch && (
            <MidiLearnMenu nodeId={nodeId} paramId={latch.id} className="arpeggiator-node__latch">
              <button
                type="button"
                title="Keep playing after the keys are released. A new press starts a new set."
                aria-pressed={latched}
                onClick={() => commitParam(nodeId, latch.id, latched ? 0 : 1)}
                className={chipButtonClass(latched ? "selected" : "neutral")}
              >
                Latch
              </button>
            </MidiLearnMenu>
          )}
        </div>

        {octaves && (
          <ParamCell name="Octaves" span="full">
            <ChipChoice nodeId={nodeId} param={octaves} labels={OCTAVE_LABELS} offset={MIN_OCTAVES} />
          </ParamCell>
        )}

        <div className="arpeggiator-node__knobs param-grid">
          {knobs.map((p) => (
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
              kind="arpeggiator"
              exposedToGroup={p.exposedToGroup}
              canExposeToGroup={data.parentGroupId !== 0}
            />
          ))}
        </div>
      </div>
    </div>
  );
}

export const ArpeggiatorNode = memo(ArpeggiatorNodeImpl);
