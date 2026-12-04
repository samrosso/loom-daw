/**
 * MIDI Transpose - MIDI in, MIDI out, every note shifted by Semitones. See
 * Source/Nodes/MidiTransposeProcessor.h.
 *
 * Bespoke rather than DeviceNode for the shift display: two keyboard rows
 * on one pitch axis, In above, Out below. Middle C (C3, note 60) is lit on
 * the In row, the key it becomes on the Out row, and an amber band joins
 * them, so the band's slant is the shift. Recent Note Ons light their own
 * In and Out keys in neutral, joined by a hairline, fading out
 * (midiNoteActivity.ts).
 *
 * The rows show six octaves, a window that always holds both ends of the
 * reference band (keyWindow). A played note outside it shows as a tick at
 * the row's edge on its side.
 *
 * Param ids are MidiTransposeProcessor.h's constexpr ids, hand-synced (no
 * shared schema, see AGENTS.md's ui/src/types.ts gotcha).
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { isBlackKey, pitchName } from "@/nodes/pianoRollShared";
import { markerAlpha, useNoteActivitySlot, type NoteMarker } from "@/nodes/midiNoteActivity";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, screenPx, vizLabel, vizShape, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor, vizEdgeColor, vizPalette } from "@/lib/viz/vizStyle";
import { tokenColor } from "@/live/overlay/slotStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const SEMITONES_PARAM_ID = 1;

// Middle C, which pitchName calls C3.
const REFERENCE_NOTE = 60;
// Six octaves and the closing C: 43 white keys.
const WINDOW_KEYS = 72;

const ROW_H = 20;
const ROW_INSET = 3;
const BLACK_KEY_DEPTH = 0.6;
const BLACK_KEY_WIDTH = 0.62;

interface Rows {
  inTop: number;
  inBottom: number;
  outTop: number;
  outBottom: number;
}

function rowsFor(box: VizBox): Rows {
  const inTop = box.y + ROW_INSET;
  const outBottom = box.y + box.h - ROW_INSET;
  return { inTop, inBottom: inTop + ROW_H, outTop: outBottom - ROW_H, outBottom };
}

/**
 * The lowest note of the six-octave window: a C, low enough to hold both
 * ends of the reference band and as close to centring them as a C allows.
 *
 * DESIGN NOTE: the window follows the shift, an octave at a time, rather
 * than spanning all 128 notes (3 px keys) or staying fixed (a +-48 shift
 * would leave the band's far end off the row). Both rows share it, so the
 * band and every marker line slant by exactly the shift.
 */
export function keyWindow(shift: number): number {
  const dest = Math.min(127, Math.max(0, REFERENCE_NOTE + shift));
  const lo = Math.min(REFERENCE_NOTE, dest);
  const hi = Math.max(REFERENCE_NOTE, dest);
  const ideal = (lo + hi) / 2 - WINDOW_KEYS / 2;
  const first = Math.max(0, Math.ceil((hi - WINDOW_KEYS) / 12) * 12);
  const last = Math.floor(lo / 12) * 12;
  let best = first;
  for (let c = first; c <= last; c += 12) if (Math.abs(c - ideal) < Math.abs(best - ideal)) best = c;
  return best;
}

interface KeyGeometry {
  /** The key's left edge and width, layout px. */
  x: number;
  w: number;
  black: boolean;
}

function keyboard(box: VizBox, start: number) {
  let whites = 0;
  for (let n = start; n <= start + WINDOW_KEYS; n++) if (!isBlackKey(n)) whites++;
  const whiteW = box.w / whites;
  // White keys in front of a note, so a black key sits on the boundary
  // between its two neighbours.
  const whitesBefore = (note: number) => {
    let c = 0;
    for (let n = start; n < note; n++) if (!isBlackKey(n)) c++;
    return c;
  };
  const key = (note: number): KeyGeometry => {
    if (isBlackKey(note)) {
      const w = whiteW * BLACK_KEY_WIDTH;
      return { x: box.x + whitesBefore(note) * whiteW - w / 2, w, black: true };
    }
    return { x: box.x + whitesBefore(note) * whiteW, w: whiteW, black: false };
  };
  const inWindow = (note: number) => note >= start && note <= start + WINDOW_KEYS;
  return { key, inWindow };
}

function keyRect(g: KeyGeometry, top: number, bottom: number, gap: number) {
  const h = g.black ? (bottom - top) * BLACK_KEY_DEPTH : bottom - top;
  return { x: g.x + (g.black ? 0 : gap / 2), y: top, w: Math.max(gap, g.w - (g.black ? 0 : gap)), h };
}

function drawRow(ctx: CanvasRenderingContext2D, box: VizBox, start: number, top: number, bottom: number): void {
  const kb = keyboard(box, start);
  const gap = devicePx(ctx);
  ctx.fillStyle = tokenColor("neutral-50", 0.1);
  for (let n = start; n <= start + WINDOW_KEYS; n++) {
    if (isBlackKey(n)) continue;
    const r = keyRect(kb.key(n), top, bottom, gap);
    ctx.fillRect(r.x, r.y, r.w, r.h);
  }
  ctx.fillStyle = tokenColor("neutral-950", 0.85);
  for (let n = start; n <= start + WINDOW_KEYS; n++) {
    if (!isBlackKey(n)) continue;
    const r = keyRect(kb.key(n), top, bottom, gap);
    ctx.fillRect(r.x, r.y, r.w, r.h);
  }
}

/** One key filled flat, with the solid look's lighter top edge. */
function litKey(ctx: CanvasRenderingContext2D, g: KeyGeometry, top: number, bottom: number, fill: string, edge: string | null): void {
  const gap = devicePx(ctx);
  const r = keyRect(g, top, bottom, gap);
  ctx.fillStyle = fill;
  ctx.fillRect(r.x, r.y, r.w, r.h);
  if (edge !== null) {
    ctx.fillStyle = edge;
    ctx.fillRect(r.x, r.y, r.w, gap);
  }
}

function drawStatic(ctx: CanvasRenderingContext2D, box: VizBox, shift: number): void {
  const start = keyWindow(shift);
  const rows = rowsFor(box);
  const kb = keyboard(box, start);
  drawRow(ctx, box, start, rows.inTop, rows.inBottom);
  drawRow(ctx, box, start, rows.outTop, rows.outBottom);

  const dest = Math.min(127, Math.max(0, REFERENCE_NOTE + shift));
  const src = kb.key(REFERENCE_NOTE);
  const dst = kb.key(dest);

  // The band: from the reference key's span under the In row to its
  // destination's span over the Out row. Its two sides are the edges.
  const area = new Path2D();
  area.moveTo(src.x, rows.inBottom);
  area.lineTo(src.x + src.w, rows.inBottom);
  area.lineTo(dst.x + dst.w, rows.outTop);
  area.lineTo(dst.x, rows.outTop);
  area.closePath();
  const line = new Path2D();
  line.moveTo(src.x, rows.inBottom);
  line.lineTo(dst.x, rows.outTop);
  line.moveTo(src.x + src.w, rows.inBottom);
  line.lineTo(dst.x + dst.w, rows.outTop);
  vizShape(ctx, "midi", { area, line });

  litKey(ctx, src, rows.inTop, rows.inBottom, vizColor("midi"), vizEdgeColor("midi"));
  litKey(ctx, dst, rows.outTop, rows.outBottom, vizColor("midi"), vizEdgeColor("midi"));
}

function drawLabels(ctx: CanvasRenderingContext2D, box: VizBox, shift: number): void {
  const start = keyWindow(shift);
  const rows = rowsFor(box);
  const kb = keyboard(box, start);
  const dest = Math.min(127, Math.max(0, REFERENCE_NOTE + shift));
  const src = kb.key(REFERENCE_NOTE);
  const dst = kb.key(dest);
  const edgeX = (g: KeyGeometry) => Math.min(box.x + box.w - 12, Math.max(box.x + 12, g.x + g.w / 2));
  vizLabel(ctx, pitchName(REFERENCE_NOTE), edgeX(src), rows.inBottom + 2, "center", "top");
  vizLabel(ctx, pitchName(dest), edgeX(dst), rows.outTop - 2, "center", "bottom");
  // The window's ends, on the Out row so they never cover the band's labels.
  vizLabel(ctx, pitchName(start), box.x + 2, rows.outBottom - 1, "left", "bottom");
  vizLabel(ctx, pitchName(start + WINDOW_KEYS), box.x + box.w - 2, rows.outBottom - 1, "right", "bottom");
}

function drawMarkers(ctx: CanvasRenderingContext2D, box: VizBox, shift: number, markers: readonly NoteMarker[], now: number): void {
  const start = keyWindow(shift);
  const rows = rowsFor(box);
  const kb = keyboard(box, start);
  const p = vizPalette();
  const s = screenPx(ctx);
  // A note off the window: a short bar at the row's end on its side.
  const edgeTick = (note: number, top: number, bottom: number) => {
    const x = note < start ? box.x : box.x + box.w - 2 * s;
    ctx.fillRect(x, top, 2 * s, bottom - top);
  };
  const centerX = (note: number) => {
    if (!kb.inWindow(note)) return note < start ? box.x : box.x + box.w;
    const g = kb.key(note);
    return g.x + g.w / 2;
  };

  ctx.save();
  for (const m of markers) {
    ctx.globalAlpha = markerAlpha(m, now);
    ctx.strokeStyle = p.markerSoft;
    ctx.lineWidth = s;
    ctx.beginPath();
    ctx.moveTo(centerX(m.inNote), rows.inBottom);
    ctx.lineTo(centerX(m.outNote), rows.outTop);
    ctx.stroke();
    ctx.fillStyle = p.marker;
    if (kb.inWindow(m.inNote)) litKey(ctx, kb.key(m.inNote), rows.inTop, rows.inBottom, p.marker, null);
    else edgeTick(m.inNote, rows.inTop, rows.inBottom);
    ctx.fillStyle = p.marker;
    if (kb.inWindow(m.outNote)) litKey(ctx, kb.key(m.outNote), rows.outTop, rows.outBottom, p.marker, null);
    else edgeTick(m.outNote, rows.outTop, rows.outBottom);
  }
  ctx.restore();
}

function TransposeKeys({ nodeId, shift }: { nodeId: number; shift: number }) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const hovered = useRef(false);
  // Read by the live draw, which outlives this render.
  const current = useRef(shift);
  current.current = shift;

  const { active, invalidate } = useNoteActivitySlot({
    nodeId,
    kind: "midiTranspose.markers",
    canvasRef,
    draw(ctx, box, markers, now) {
      drawMarkers(ctx, box, current.current, markers, now);
      if (hovered.current) drawLabels(ctx, box, current.current);
    },
  });

  useEffect(() => invalidate(), [invalidate, shift]);

  return (
    <VizCanvas
      ref={canvasRef}
      height={VIZ_HEIGHT.standard}
      className="midi-transpose-node__keys"
      deps={[active, shift]}
      hoverLabels={!active}
      onHoverChange={(over) => {
        hovered.current = over;
        invalidate();
      }}
      draw={({ ctx, box, hover }) => {
        drawStatic(ctx, box, shift);
        if (hover && !active) drawLabels(ctx, box, shift);
      }}
    />
  );
}

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function MidiTransposeNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const semitones: ParamDescriptor | undefined = data.params.find((p) => p.id === SEMITONES_PARAM_ID);
  // The processor rounds to a whole semitone; so does the display.
  const shift = Math.round(semitones?.value ?? 0);

  return (
    <div className={`midi-transpose-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="midi-transpose-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Transpose" />
      </div>

      <div className="midi-transpose-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="midi-transpose-node__visualizer-wrap node-box__params">
        <TransposeKeys nodeId={nodeId} shift={shift} />
      </div>

      {semitones && (
        <div className="midi-transpose-node__params node-box__params">
          <div className="param-grid">
            <ParamKnob
              nodeId={nodeId}
              paramId={semitones.id}
              name={semitones.name}
              value={semitones.value}
              rangeStart={semitones.rangeStart}
              rangeEnd={semitones.rangeEnd}
              resetValue={semitones.resetValue}
              stepped={semitones.stepped}
              logarithmic={semitones.logarithmic}
              mappedControlPort={semitones.mappedControlPort}
              kind="midiTranspose"
              exposedToGroup={semitones.exposedToGroup}
              canExposeToGroup={data.parentGroupId !== 0}
            />
          </div>
        </div>
      )}
    </div>
  );
}

export const MidiTransposeNode = memo(MidiTransposeNodeImpl);
