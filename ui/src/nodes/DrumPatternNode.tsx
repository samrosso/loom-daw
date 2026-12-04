/**
 * The Drum Pattern node (Source/Nodes/DrumPatternProcessor.h): 16 lanes on
 * MIDI notes 36..51, one per Drum Kit pad, a step grid of up to 64 steps,
 * plain MIDI out. Hits are MidiNoteDescriptors (pitch = lane note, start on
 * the step grid, one step long), sent whole through setDrumPatternSteps.
 *
 * Cells: a click toggles a hit at velocity 100, Shift+click toggles an
 * accent (127), and a vertical drag on a lit cell sets its velocity 1..127.
 * Each gesture commits once, on pointer up, one undo step. A cell's opacity
 * shows its velocity, in the Sequencer's accent.
 *
 * Lane labels: when MIDI Out has a direct edge to a Drum Kit, each lane
 * shows that kit's pad name (several kits: the lowest edge id wins). That
 * lookup reads the store's own edges and nodes, frontend only; tunnels and
 * groups are not followed. Otherwise lanes show the note name, C1 to D#2.
 * "Compact" hides lanes with no hits and no loaded pad; on by default while
 * a kit is wired, view state only.
 */
import { memo, useState, type PointerEvent } from "react";
import { type NodeProps } from "@xyflow/react";
import { useGraphStore, useNodesIgnoringPosition, type LoomNode } from "@/store";
import { useLiveValue } from "@/live/useLive";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { PianoRollPlayhead, pitchName } from "@/nodes/pianoRollShared";
import { stepLengthBeatsForRateIndex } from "@/nodes/sequencerShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { Select, type SelectOption } from "@/lib/Select";
import { LengthField } from "@/lib/length/LengthField";
import { VerticalWrapDrag } from "@/lib/drag/wrapDrag";
import { NOTE_DIVISION_LABELS } from "@/lib/length/lengthUnits";
import type { DrumPadInfo, MidiNoteDescriptor, PortDescriptor } from "@/types";

// Source/Nodes/DrumPatternProcessor.h's ids, hand-synced (AGENTS.md gotcha 8).
const NUM_LANES = 16;
const FIRST_NOTE = 36;
const MIN_STEPS = 1;
const MAX_STEPS = 64;
const RATE_PARAM_ID = 1;
const SWING_PARAM_ID = 2;
const ONE_SHOT_PARAM_ID = 3;
const MIDI_OUT_PORT_ID = 1;
// DrumKitProcessor::midiInPortId.
const KIT_MIDI_IN_PORT_ID = 1;

const DEFAULT_VELOCITY = 100 / 127;
const ACCENT_VELOCITY = 1;

const CELL_W = 16;
const CELL_H = 14;
const LABEL_W = 64;
// Pixels of vertical drag per MIDI velocity step.
const DRAG_PX_PER_VELOCITY = 0.75;

const RATE_OPTIONS: SelectOption[] = NOTE_DIVISION_LABELS.map((label, i) => ({ value: i, label }));

const toMidi = (v: number) => Math.max(1, Math.min(127, Math.round(v * 127)));

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// The pads of the Drum Kit wired straight from this node's MIDI Out, lowest
// edge id first, or null when none is.
function useWiredKitPads(nodeId: number): DrumPadInfo[] | null {
  const edges = useGraphStore((s) => s.edges);
  const nodes = useNodesIgnoringPosition();

  let best: { edgeId: number; pads: DrumPadInfo[] } | null = null;
  for (const e of edges) {
    if (Number(e.source) !== nodeId || Number(e.sourceHandle) !== MIDI_OUT_PORT_ID) continue;
    if (Number(e.targetHandle) !== KIT_MIDI_IN_PORT_ID) continue;
    const target = nodes.find((n) => n.id === e.target);
    if (target?.data.kind !== "drumKit") continue;
    const edgeId = Number(e.id);
    if (best === null || edgeId < best.edgeId) best = { edgeId, pads: target.data.drumPads ?? [] };
  }
  return best?.pads ?? null;
}

interface CellProps {
  lane: number;
  step: number;
  velocity: number | undefined;
  beatBoundary: boolean;
  onCommit: (lane: number, step: number, velocity: number | null) => void;
}

// One step of one lane. A plain click toggles, Shift+click toggles the
// accent, a vertical drag on a lit cell previews its velocity locally and
// commits on release.
function CellImpl({ lane, step, velocity, beatBoundary, onCommit }: CellProps) {
  const [preview, setPreview] = useState<number | null>(null);
  const [drag, setDrag] = useState<{ y: number; base: number; moved: boolean; shift: boolean; wrap: VerticalWrapDrag } | null>(
    null
  );
  const lit = velocity !== undefined;
  const shown = preview ?? velocity;

  const onPointerDown = (e: PointerEvent<HTMLDivElement>) => {
    if (e.button !== 0) return;
    e.stopPropagation();
    e.currentTarget.setPointerCapture(e.pointerId);
    setDrag({
      y: e.clientY,
      base: velocity ?? DEFAULT_VELOCITY,
      moved: false,
      shift: e.shiftKey,
      wrap: new VerticalWrapDrag(e.clientY),
    });
  };
  const onPointerMove = (e: PointerEvent<HTMLDivElement>) => {
    if (!drag || !lit) return;
    const dy = drag.y - drag.wrap.update(e.clientY);
    if (!drag.moved && Math.abs(dy) < 3) return;
    if (!drag.moved) setDrag({ ...drag, moved: true });
    setPreview(toMidi(drag.base + dy / DRAG_PX_PER_VELOCITY / 127) / 127);
  };
  const onPointerUp = () => {
    if (!drag) return;
    drag.wrap.end();
    if (drag.moved && preview !== null) {
      onCommit(lane, step, preview);
    } else if (drag.shift) {
      onCommit(lane, step, lit && velocity >= ACCENT_VELOCITY - 1e-6 ? DEFAULT_VELOCITY : ACCENT_VELOCITY);
    } else {
      onCommit(lane, step, lit ? null : DEFAULT_VELOCITY);
    }
    setDrag(null);
    setPreview(null);
  };

  return (
    <div
      className={`drum-pattern-node__cell${beatBoundary ? " drum-pattern-node__cell--beat" : ""}`}
      title={lit ? `Velocity ${toMidi(shown ?? 0)}` : undefined}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={onPointerUp}
      onPointerCancel={() => {
        drag?.wrap.end();
        setDrag(null);
        setPreview(null);
      }}
    >
      {shown !== undefined && (
        <span className="drum-pattern-node__hit" style={{ opacity: 0.25 + 0.75 * shown }} />
      )}
    </div>
  );
}
const Cell = memo(CellImpl);

function DrumPatternNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];

  const rateParam = data.params.find((p) => p.id === RATE_PARAM_ID);
  const swingParam = data.params.find((p) => p.id === SWING_PARAM_ID);
  const oneShotParam = data.params.find((p) => p.id === ONE_SHOT_PARAM_ID);
  const isOneShot = (oneShotParam?.value ?? 0) >= 0.5;
  const anchorPpq = useLiveValue("sequencerAnchors", nodeId, 0);

  const stepBeats = stepLengthBeatsForRateIndex(rateParam?.value);
  const patternLengthBeats = data.patternLengthBeats ?? 16 * stepBeats;
  const numSteps = Math.max(MIN_STEPS, Math.min(MAX_STEPS, Math.round(patternLengthBeats / stepBeats)));

  const setDrumPatternSteps = useGraphStore((s) => s.setDrumPatternSteps);
  const setDrumPatternRate = useGraphStore((s) => s.setDrumPatternRate);

  const kitPads = useWiredKitPads(nodeId);
  const [compactChoice, setCompactChoice] = useState<boolean | null>(null);
  const compact = compactChoice ?? kitPads !== null;

  // lane -> step -> velocity
  const grid = new Map<number, Map<number, number>>();
  for (const n of notes) {
    const lane = n.pitch - FIRST_NOTE;
    const step = Math.round(n.startBeat / stepBeats);
    if (lane < 0 || lane >= NUM_LANES || step < 0 || step >= numSteps) continue;
    if (!grid.has(lane)) grid.set(lane, new Map());
    grid.get(lane)!.set(step, n.velocity);
  }

  const allLanes = Array.from({ length: NUM_LANES }, (_, i) => NUM_LANES - 1 - i);   // highest note on top
  const compactLanes = allLanes.filter((lane) => grid.has(lane) || (kitPads?.[lane]?.path ?? "") !== "");
  const lanes = compact && compactLanes.length > 0 ? compactLanes : allLanes;

  const laneLabel = (lane: number) => kitPads?.[lane]?.name ?? pitchName(FIRST_NOTE + lane);

  const commitCell = (lane: number, step: number, velocity: number | null) => {
    const pitch = FIRST_NOTE + lane;
    const startBeat = step * stepBeats;
    const rest = notes.filter((n) => !(n.pitch === pitch && Math.abs(n.startBeat - startBeat) < 1e-6));
    const next: MidiNoteDescriptor[] =
      velocity === null ? rest : [...rest, { pitch, startBeat, lengthBeats: stepBeats, velocity }];
    void setDrumPatternSteps(nodeId, next, patternLengthBeats);
  };

  const changeLength = (beats: number) => {
    if (!Number.isFinite(beats)) return;
    const steps = Math.max(MIN_STEPS, Math.min(MAX_STEPS, Math.round(beats / stepBeats)));
    const length = steps * stepBeats;
    const kept = notes.filter((n) => n.startBeat < length - 1e-9);
    void setDrumPatternSteps(nodeId, kept, length);
  };

  return (
    <div className={`drum-pattern-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="drum-pattern-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Drum Pattern" className="drum-pattern-node__title" />
        <div className="drum-pattern-node__field" title="Rate: the note value one step represents">
          <span>Rate</span>
          <Select
            className="drum-pattern-node__rate-select"
            options={RATE_OPTIONS}
            value={Math.round(rateParam?.value ?? 1)}
            onChange={(v) => void setDrumPatternRate(nodeId, Math.round(v))}
          />
        </div>
        <LengthField
          beats={patternLengthBeats}
          onChange={changeLength}
          min={MIN_STEPS * stepBeats}
          max={MAX_STEPS * stepBeats}
          className="drum-pattern-node__length-field"
        />
        <button
          type="button"
          aria-pressed={compact}
          className={chipButtonClass(compact ? "selected" : "neutral")}
          title={compact ? "Show all 16 lanes" : "Hide lanes with no hits and no loaded pad"}
          onClick={() => setCompactChoice(!compact)}
        >
          Compact
        </button>
      </div>

      <div className="drum-pattern-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="nodrag nopan nowheel drum-pattern-node__grid-scroll">
        <div className="drum-pattern-node__grid" style={{ width: LABEL_W + numSteps * CELL_W }}>
          {lanes.map((lane) => (
            <div key={lane} className="drum-pattern-node__lane" style={{ height: CELL_H }}>
              <span
                className="drum-pattern-node__lane-label"
                style={{ width: LABEL_W }}
                title={`${laneLabel(lane)} (${pitchName(FIRST_NOTE + lane)})`}
              >
                {laneLabel(lane)}
              </span>
              {Array.from({ length: numSteps }, (_, step) => (
                <Cell
                  key={step}
                  lane={lane}
                  step={step}
                  velocity={grid.get(lane)?.get(step)}
                  beatBoundary={step % 4 === 0}
                  onCommit={commitCell}
                />
              ))}
            </div>
          ))}
          <PianoRollPlayhead
            numSteps={numSteps}
            patternLengthBeats={patternLengthBeats}
            rowCount={lanes.length}
            cellPx={CELL_W}
            rowPx={CELL_H}
            labelWidthPx={LABEL_W}
            stepLengthBeats={stepBeats}
            anchorPpq={anchorPpq}
            oneShot={isOneShot}
          />
        </div>
      </div>

      <div className="drum-pattern-node__footer node-box__params">
        {swingParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={swingParam.id}
            name={swingParam.name}
            value={swingParam.value}
            rangeStart={swingParam.rangeStart}
            rangeEnd={swingParam.rangeEnd}
            resetValue={swingParam.resetValue}
            stepped={swingParam.stepped}
            logarithmic={swingParam.logarithmic}
            mappedControlPort={swingParam.mappedControlPort}
            kind="drumPattern"
          />
        )}
        {oneShotParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={oneShotParam.id}
            name={oneShotParam.name}
            value={oneShotParam.value}
            rangeStart={oneShotParam.rangeStart}
            rangeEnd={oneShotParam.rangeEnd}
            resetValue={oneShotParam.resetValue}
            stepped={oneShotParam.stepped}
            logarithmic={oneShotParam.logarithmic}
            mappedControlPort={oneShotParam.mappedControlPort}
          />
        )}
      </div>
    </div>
  );
}

export const DrumPatternNode = memo(DrumPatternNodeImpl);
