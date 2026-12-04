/**
 * Pitch Tracker - audio in, MIDI out. See Source/Nodes/PitchTrackerProcessor.h.
 * Every setting is an ordinary param: Range Low/High as stepped note selects,
 * Threshold, Confidence and Min Length as the shared ParamKnob.
 *
 * The readout and the trail are live overlay slots fed by the
 * pitchTrackerStates channel. The readout shows the note being sent, the
 * detected pitch in cents and Hz, and a confidence bar marked at the
 * Confidence param. The trail scrolls right to left: the detected pitch as
 * a line, the MIDI notes sent as bars behind it. Each tick carries only the
 * analysis hops new since the previous one, so the trail history lives in
 * this component's closure, never in the store.
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { pitchName } from "@/nodes/pianoRollShared";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn, insideBorder, textStyleOf, tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import {
  CONFIDENCE_PARAM_ID,
  MIN_LENGTH_PARAM_ID,
  RANGE_HIGH_PARAM_ID,
  RANGE_LOW_PARAM_ID,
  THRESHOLD_PARAM_ID,
} from "@/nodes/pitchTrackerShared";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const TRAIL_SECONDS = 4;
// Hops kept: TRAIL_SECONDS at the processor's ~200 hops/s, with headroom.
const HISTORY = 2048;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function noteToHz(note: number): number {
  return 440 * Math.pow(2, (note - 69) / 12);
}

function formatHz(hz: number): string {
  return hz >= 1000 ? `${(hz / 1000).toFixed(2)} kHz` : `${hz.toFixed(1)} Hz`;
}

interface Trail {
  pitch: Float32Array;
  note: Int16Array;
  write: number;
  count: number;
  lastSeq: number;
}

function PitchDisplay({
  nodeId,
  rangeLow,
  rangeHigh,
  confidenceMin,
}: {
  nodeId: number;
  rangeLow: number;
  rangeHigh: number;
  confidenceMin: number;
}) {
  const noteRef = useRef<HTMLDivElement>(null);
  const detailRef = useRef<HTMLDivElement>(null);
  const confRef = useRef<HTMLDivElement>(null);
  const trailRef = useRef<HTMLDivElement>(null);
  const trail = useRef<Trail>({
    pitch: new Float32Array(HISTORY),
    note: new Int16Array(HISTORY),
    write: 0,
    count: 0,
    lastSeq: -1,
  });

  const props = useRef({ rangeLow, rangeHigh, confidenceMin });
  props.current = { rangeLow, rangeHigh, confidenceMin };

  const { invalidate } = useLiveSlot({
    kind: "pitchTracker.display",
    sources: [{ channel: "pitchTrackerStates", key: nodeId }],
    parts: () => [noteRef.current, detailRef.current, confRef.current, trailRef.current],
    onData() {
      const s = liveStore.get("pitchTrackerStates", nodeId);
      const t = trail.current;
      if (s === undefined || s.seq === t.lastSeq) return;
      t.lastSeq = s.seq;
      for (let i = 0; i < s.pitches.length; i++) {
        t.pitch[t.write] = s.pitches[i];
        t.note[t.write] = s.notes[i];
        t.write = (t.write + 1) % HISTORY;
        t.count = Math.min(HISTORY, t.count + 1);
      }
    },
    draw(ctx, [notePart, detailPart, confPart, trailPart]) {
      const s = liveStore.get("pitchTrackerStates", nodeId);
      const { rangeLow: lowNote, rangeHigh: highNote, confidenceMin: confMin } = props.current;
      const midi = PORT_COLORS.midi;
      const audio = PORT_COLORS.audio;
      const muted = tokenColor("neutral-500");

      // --- readout -------------------------------------------------------
      const sounding = s?.sounding ?? -1;
      drawTextIn(ctx, notePart, sounding >= 0 ? pitchName(sounding) : "--", sounding >= 0 ? midi : muted);

      const note = s?.note ?? -1;
      if (note >= 0) {
        const nearest = Math.round(note);
        const cents = Math.round((note - nearest) * 100);
        const sign = cents > 0 ? "+" : cents < 0 ? "-" : "±";
        drawTextIn(ctx, detailPart, `${pitchName(nearest)} ${sign}${Math.abs(cents)}¢  ${formatHz(noteToHz(note))}`);
      } else {
        drawTextIn(ctx, detailPart, "No pitch", muted);
      }

      const bar = insideBorder(confPart);
      if (bar.w > 0 && bar.h > 0) {
        const conf = s?.confidence ?? 0;
        ctx.fillStyle = conf >= confMin ? midi : tokenColor("neutral-600");
        ctx.fillRect(bar.x, bar.y, bar.w * Math.max(0, Math.min(1, conf)), bar.h);
        ctx.fillStyle = tokenColor("neutral-300");
        ctx.fillRect(bar.x + bar.w * confMin - 0.5, bar.y - 1, 1, bar.h + 2);
      }

      // --- trail ---------------------------------------------------------
      const box = insideBorder(trailPart);
      if (box.w <= 0 || box.h <= 0 || trailPart.el === null) return;

      const lo = Math.min(lowNote, highNote) - 0.5;
      const hi = Math.max(lowNote, highNote) + 0.5;
      const yOf = (n: number) => box.y + box.h * (1 - (n - lo) / (hi - lo));
      const semitone = box.h / (hi - lo);

      // Semitone lines where they fit, every C brighter and named.
      const text = textStyleOf(trailPart.el);
      ctx.font = text.font;
      ctx.letterSpacing = "0px";
      ctx.textAlign = "left";
      ctx.textBaseline = "bottom";
      for (let n = Math.ceil(lo); n <= Math.floor(hi); n++) {
        const isC = n % 12 === 0;
        if (!isC && semitone < 4) continue;
        const y = Math.round(yOf(n)) + 0.5;
        ctx.fillStyle = tokenColor(isC ? "neutral-700" : "neutral-800", isC ? 1 : 0.6);
        ctx.fillRect(box.x, y, box.w, 1);
        if (isC) {
          ctx.fillStyle = muted;
          ctx.fillText(pitchName(n), box.x + 2, y - 1);
        }
      }

      const t = trail.current;
      const fps = s?.fps && s.fps > 0 ? s.fps : 200;
      const visible = Math.min(t.count, Math.ceil(fps * TRAIL_SECONDS));
      if (visible === 0) return;
      const dx = box.w / (fps * TRAIL_SECONDS);
      // Index `age` hops back from the newest, which sits at the right edge.
      const at = (age: number) => (t.write - 1 - age + HISTORY * 2) % HISTORY;
      const xOf = (age: number) => box.x + box.w - age * dx;

      // Note bars: runs of the same sounding note.
      ctx.fillStyle = tokenColor("amber-400", 0.35);
      let runNote = -1;
      let runStart = 0;
      for (let age = visible - 1; age >= -1; age--) {
        const n = age >= 0 ? t.note[at(age)] : -1;
        if (n === runNote) continue;
        if (runNote >= 0) {
          const x0 = xOf(runStart);
          const x1 = xOf(age + 1) + dx;
          const yc = yOf(runNote);
          const h = Math.max(2, semitone);
          ctx.fillRect(x0, yc - h / 2, Math.max(1, x1 - x0), h);
        }
        runNote = n;
        runStart = age;
      }

      // Pitch line, broken wherever a hop was unvoiced.
      ctx.strokeStyle = audio;
      ctx.lineWidth = 1.5;
      ctx.lineJoin = "round";
      ctx.beginPath();
      let pen = false;
      for (let age = visible - 1; age >= 0; age--) {
        const p = t.pitch[at(age)];
        if (p < 0 || p < lo - 1 || p > hi + 1) {
          pen = false;
          continue;
        }
        const x = xOf(age);
        const y = yOf(p);
        if (pen) ctx.lineTo(x, y);
        else ctx.moveTo(x, y);
        pen = true;
      }
      ctx.stroke();
    },
  });

  // The range sets the trail's scale and Confidence the bar's mark: redraw
  // when either moves, even with the audio stopped.
  useEffect(() => invalidate(), [invalidate, rangeLow, rangeHigh, confidenceMin]);

  return (
    <div className="pitch-tracker-node__display">
      <div className="pitch-tracker-node__readout">
        <div ref={noteRef} className="pitch-tracker-node__note" />
        <div className="pitch-tracker-node__readout-side">
          <div ref={detailRef} className="pitch-tracker-node__detail" />
          <div ref={confRef} className="pitch-tracker-node__confidence" title="Confidence, marked at the Confidence setting" />
        </div>
      </div>
      <div ref={trailRef} className="pitch-tracker-node__trail node-box__visualizer" />
    </div>
  );
}

function PitchTrackerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const rangeLow = byId(RANGE_LOW_PARAM_ID);
  const rangeHigh = byId(RANGE_HIGH_PARAM_ID);
  const confidence = byId(CONFIDENCE_PARAM_ID);
  const knobs = [byId(THRESHOLD_PARAM_ID), confidence, byId(MIN_LENGTH_PARAM_ID)].filter(
    (p): p is ParamDescriptor => p !== undefined,
  );

  const renderParam = (p: ParamDescriptor) => (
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
      kind="pitchTracker"
      exposedToGroup={p.exposedToGroup}
      canExposeToGroup={data.parentGroupId !== 0}
    />
  );

  return (
    <div className={`pitch-tracker-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="pitch-tracker-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Pitch Tracker" />
      </div>

      <div className="pitch-tracker-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="pitch-tracker-node__body node-box__params">
        <PitchDisplay
          nodeId={nodeId}
          rangeLow={Math.round(rangeLow?.value ?? 36)}
          rangeHigh={Math.round(rangeHigh?.value ?? 84)}
          confidenceMin={confidence?.value ?? 0.8}
        />
        {rangeLow && renderParam(rangeLow)}
        {rangeHigh && renderParam(rangeHigh)}
        <div className="pitch-tracker-node__knobs param-grid">{knobs.map(renderParam)}</div>
      </div>
    </div>
  );
}

export const PitchTrackerNode = memo(PitchTrackerNodeImpl);
