/**
 * Pitch Shifter node: Live/HQ switch, readout, interval ruler.
 * Readouts are param-driven, matching processBlock's math.
 * Feedback steps repeat at multiples of the shift.
 * Param ids are hand-synced with PitchShifterProcessor.h.
 */
import { memo, useEffect } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamChips } from "@/nodes/ParamChips";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { screenPx, vizLabel, vizVLine, type VizBox } from "@/lib/viz/vizDraw";
import { VIZ_FILL_ALPHA, VIZ_HEIGHT, VIZ_STROKE_SCREEN_PX, vizColor, vizEdgeColor, vizPalette } from "@/lib/viz/vizStyle";
import { formatMs, formatPitchRatio, formatSemitones } from "@/lib/format";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const MODE_PARAM_ID = 1;
const SEMITONES_PARAM_ID = 2;
const FINE_PARAM_ID = 3;
const WINDOW_PARAM_ID = 4;
const FEEDBACK_PARAM_ID = 5;
const MIX_PARAM_ID = 6;

// fftSize is the HQ latency in samples.
const MODE_LIVE = 0;
const HQ_LATENCY_SAMPLES = 2048;

const MODE_CHOICES = [
  { label: "Live", title: "Live: a two-tap delay line, no latency. Window sets the grain" },
  { label: "HQ", title: "HQ: a phase vocoder, smoother on chords and pads, with latency" },
] as const;

// Semitones +-24 plus Fine +-100 ct.
const AXIS_ST = 25;
const OCTAVE_LINES = [-24, -12, 12, 24];
// Cascade steps fainter than this are not drawn.
const MIN_CASCADE_ALPHA = 0.1;

const INTERVALS = [
  "unison",
  "minor 2nd",
  "major 2nd",
  "minor 3rd",
  "major 3rd",
  "fourth",
  "tritone",
  "fifth",
  "minor 6th",
  "major 6th",
  "minor 7th",
  "major 7th",
];

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

/** The nearest equal-tempered interval, "Octave + fifth up". */
export function intervalName(shiftSt: number): string {
  const n = Math.round(shiftSt);
  const abs = Math.abs(n);
  if (abs === 0) return "Unison";
  const octaves = Math.floor(abs / 12);
  const rest = abs % 12;
  const octaveText = octaves === 1 ? "octave" : `${octaves} octaves`;
  const name = octaves === 0 ? INTERVALS[rest] : rest === 0 ? octaveText : `${octaveText} + ${INTERVALS[rest]}`;
  return `${name.charAt(0).toUpperCase()}${name.slice(1)} ${n > 0 ? "up" : "down"}`;
}

function drawRuler(ctx: CanvasRenderingContext2D, box: VizBox, shiftSt: number, feedback: number, hover: boolean): void {
  const x = (st: number) => box.x + ((st + AXIS_ST) / (2 * AXIS_ST)) * box.w;
  const edgeW = VIZ_STROKE_SCREEN_PX * screenPx(ctx);
  const x0 = x(0);

  for (const st of OCTAVE_LINES) vizVLine(ctx, box, x(st));
  vizVLine(ctx, box, x0, vizPalette().zero);

  // One step per pass, each Feedback times weaker.
  if (Math.abs(shiftSt) >= 0.005) {
    for (let k = 1; ; k++) {
      const end = k * shiftSt;
      const strength = feedback ** (k - 1);
      if (Math.abs(end) > AXIS_ST || strength < MIN_CASCADE_ALPHA) break;
      const xa = x((k - 1) * shiftSt);
      const xb = x(end);
      ctx.fillStyle = vizColor("audio", VIZ_FILL_ALPHA * strength);
      ctx.fillRect(Math.min(xa, xb), box.y, Math.abs(xb - xa), box.h);
      // Lighter edge where the pitch lands.
      ctx.save();
      ctx.globalAlpha = strength;
      ctx.fillStyle = vizEdgeColor("audio");
      ctx.fillRect(xb - edgeW / 2, box.y, edgeW, box.h);
      ctx.restore();
    }
  }

  if (!hover) return;
  const y = box.y + box.h - 2;
  vizLabel(ctx, formatSemitones(-24), x(-24) - 2, y, "left", "bottom");
  vizLabel(ctx, formatSemitones(-12), x(-12), y, "center", "bottom");
  vizLabel(ctx, formatSemitones(0), x0, y, "center", "bottom");
  vizLabel(ctx, formatSemitones(12), x(12), y, "center", "bottom");
  vizLabel(ctx, formatSemitones(24), x(24) + 2, y, "right", "bottom");
}

function PitchRuler({ shiftSt, feedback }: { shiftSt: number; feedback: number }) {
  return (
    <VizCanvas
      height={VIZ_HEIGHT.preview}
      className="pitch-shifter-node__ruler"
      deps={[shiftSt, feedback]}
      draw={({ ctx, box, hover }) => drawRuler(ctx, box, shiftSt, feedback, hover)}
    />
  );
}

// DESIGN NOTE: latency is computed here, not pushed.
// It is constant and the rate is known.
function LatencyBadge() {
  const sampleRate = useGraphStore((s) => s.audioDeviceSettings?.sampleRate ?? 0);
  const known = useGraphStore((s) => s.audioDeviceSettings !== null);
  const fetchAudioDeviceSettings = useGraphStore((s) => s.fetchAudioDeviceSettings);
  useEffect(() => {
    if (!known) void fetchAudioDeviceSettings();
  }, [known, fetchAudioDeviceSettings]);
  if (sampleRate <= 0) return null;
  return (
    <span
      className="pitch-shifter-node__latency"
      title={`Latency HQ mode reports to the graph: ${HQ_LATENCY_SAMPLES} samples`}
    >
      {formatMs((HQ_LATENCY_SAMPLES / sampleRate) * 1000)}
    </span>
  );
}

function PitchShifterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const modeParam = byId(MODE_PARAM_ID);
  const live = Math.round(modeParam?.value ?? 1) === MODE_LIVE;
  const shiftSt = (byId(SEMITONES_PARAM_ID)?.value ?? 0) + (byId(FINE_PARAM_ID)?.value ?? 0) / 100;
  const ratio = 2 ** (shiftSt / 12);
  const feedback = byId(FEEDBACK_PARAM_ID)?.value ?? 0;
  const exact = Math.abs(shiftSt - Math.round(shiftSt)) < 0.005;

  const knob = (param: ParamDescriptor | undefined) =>
    param && (
      <ParamKnob
        nodeId={nodeId}
        paramId={param.id}
        name={param.name}
        value={param.value}
        rangeStart={param.rangeStart}
        rangeEnd={param.rangeEnd}
        resetValue={param.resetValue}
        stepped={param.stepped}
        logarithmic={param.logarithmic}
        mappedControlPort={param.mappedControlPort}
        kind="pitchShifter"
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  return (
    <div className={`pitch-shifter-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="pitch-shifter-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Pitch Shifter" />
      </div>

      <div className="pitch-shifter-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="pitch-shifter-node__top node-box__params">
        {modeParam && (
          <div className="pitch-shifter-node__mode">
            <ParamChips nodeId={nodeId} param={modeParam} options={MODE_CHOICES} look="segment-fill" />
            {!live && <LatencyBadge />}
          </div>
        )}
        <div className="pitch-shifter-node__readout">
          <div className="pitch-shifter-node__readout-row">
            <span className="pitch-shifter-node__shift">{formatSemitones(shiftSt)}</span>
            <span className="pitch-shifter-node__ratio" title="Frequency ratio">
              {formatPitchRatio(ratio)}
            </span>
          </div>
          <span className="pitch-shifter-node__interval" title="Nearest equal-tempered interval">
            {exact ? "" : "≈ "}
            {intervalName(shiftSt)}
          </span>
        </div>
        <PitchRuler shiftSt={shiftSt} feedback={feedback} />
      </div>

      <div className="pitch-shifter-node__params node-box__params">
        {/* Window is Live only: grain size. */}
        <ParamGroup title="Pitch">
          {knob(byId(SEMITONES_PARAM_ID))}
          {knob(byId(FINE_PARAM_ID))}
          {live && knob(byId(WINDOW_PARAM_ID))}
        </ParamGroup>

        {/* HQ delays the dry side to match. */}
        <ParamGroup title="Output">
          {knob(byId(FEEDBACK_PARAM_ID))}
          {knob(byId(MIX_PARAM_ID))}
        </ParamGroup>
      </div>
    </div>
  );
}

export const PitchShifterNode = memo(PitchShifterNodeImpl);
