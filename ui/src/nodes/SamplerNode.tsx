/**
 * Sampler node: polyphonic MIDI sample playback.
 * One-Shot hides the Loop tab and turns Env into Fades.
 * Start, End and loop points drag on the waveform.
 * Peaks are fetched on samplePath change; playhead pushed.
 *
 * Classic envelope: Attack from Start, Release into End.
 * Sustain fills what is left, never negative.
 * One-Shot draws linear fades ending at End.
 */
import { memo, useRef, useState, type PointerEvent } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { useNodeTab, useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { VizCanvas, type VizDrawArgs } from "@/lib/viz/VizCanvas";
import { fitPath, vizHLine, vizMarker, vizShade, vizShape, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizPalette } from "@/lib/viz/vizStyle";
import { pointerFraction, SampleWaveformStatus, useSampleWaveform, WaveformPlaceholder, WaveformTimes } from "@/lib/viz/SampleWaveform";
import { useIsOverview } from "@/OverviewContext";
import { clamp } from "@/lib/math";
import { portsByDirection } from "@/lib/ports";
import { ParamChips, ParamSwitch } from "@/nodes/ParamChips";
import { SamplePicker } from "@/nodes/SamplePicker";
import type { ParamDescriptor, SampleWaveformWindow } from "@/types";
import { formatMs, formatPercent, formatSeconds } from "@/lib/format";

// Hand-synced with SamplerProcessor.h ids.
const GAIN_PARAM_ID = 1;
const PAN_PARAM_ID = 2;
const ATTACK_PARAM_ID = 3;
const RELEASE_PARAM_ID = 4;
const TUNE_PARAM_ID = 5;
const LOOP_PARAM_ID = 6;
const ONE_SHOT_PARAM_ID = 7;
const DECAY_PARAM_ID = 8;
const SUSTAIN_PARAM_ID = 9;
const START_PARAM_ID = 10;
const END_PARAM_ID = 11;
const GATE_PARAM_ID = 12;
const LOOP_FADE_PARAM_ID = 13;
const LOOP_FADE_TIME_PARAM_ID = 14;
const ROOT_PARAM_ID = 15;
const VELOCITY_PARAM_ID = 16;
const BEND_RANGE_PARAM_ID = 17;
const LOOP_START_PARAM_ID = 18;
const LOOP_END_PARAM_ID = 19;
const REVERSE_PARAM_ID = 20;
const VOICES_PARAM_ID = 21;
const VOICE_MODE_PARAM_ID = 22;
const GLIDE_PARAM_ID = 23;
const GLIDE_MODE_PARAM_ID = 24;
const KEY_LOW_PARAM_ID = 25;
const KEY_HIGH_PARAM_ID = 26;

// Minimum gap between dragged markers.
const MIN_MARKER_GAP = 0.005;
// Looping: top band drags loop points, else Start/End.
const LOOP_HANDLE_BAND = 14;
// Grab radius, viewBox units.
const MARKER_HIT_RADIUS = 8;

const WAVEFORM_WIDTH = 232;
const WAVEFORM_HEIGHT = VIZ_HEIGHT.meter;
const WAVEFORM_MARGIN = 2; // keeps full peaks off the frame

// Envelope is unipolar: bottom silent, top full.
function envelopeY(level: number): number {
  return WAVEFORM_HEIGHT - WAVEFORM_MARGIN - clamp(level, 0, 1) * (WAVEFORM_HEIGHT - 2 * WAVEFORM_MARGIN);
}

// Attack, Decay and Release turn points.
// Each is clamped to the previous, never doubling back.
function envelopeCurveXs(
  attackFrac: number,
  decayFrac: number,
  releaseFrac: number,
  startX: number,
  endX: number,
): readonly [number, number, number] {
  const x1 = Math.min(endX, startX + clamp(attackFrac, 0, 1) * WAVEFORM_WIDTH);
  const x2 = Math.max(x1, Math.min(endX, startX + clamp(attackFrac + decayFrac, 0, 1) * WAVEFORM_WIDTH));
  const x3 = Math.max(x2, Math.min(endX, endX - clamp(releaseFrac, 0, 1) * WAVEFORM_WIDTH));
  return [x1, x2, x3];
}

// Mirrors exponentialFall() in DspCoefficients.h.
const FALL_CURVATURE = 3;
const FALL_FLOOR = Math.exp(-FALL_CURVATURE);
function exponentialFall(u: number): number {
  return (Math.exp(-FALL_CURVATURE * clamp(u, 0, 1)) - FALL_FLOOR) / (1 - FALL_FLOOR);
}

const CURVE_STEPS = 16;
const ONE_SHOT_STEPS = 48;

function envelopePoint(x: number, level: number): string {
  return `${x.toFixed(1)},${envelopeY(level).toFixed(1)}`;
}

// Zero at both ends, so "Z" closes the area.
function classicEnvelopePath(
  startX: number,
  endX: number,
  [x1, x2, x3]: readonly [number, number, number],
  sustainLevel: number,
): string {
  const points = [envelopePoint(startX, 0), envelopePoint(x1, 1)];
  for (let k = 1; k <= CURVE_STEPS; k++) {
    const u = k / CURVE_STEPS;
    points.push(envelopePoint(x1 + (x2 - x1) * u, sustainLevel + (1 - sustainLevel) * exponentialFall(u)));
  }
  points.push(envelopePoint(x3, sustainLevel));
  for (let k = 1; k <= CURVE_STEPS; k++) {
    const u = k / CURVE_STEPS;
    points.push(envelopePoint(x3 + (endX - x3) * u, sustainLevel * exponentialFall(u)));
  }
  return `M${points.join(" L")} Z`;
}

// Fade In times Fade Out, with exact corners.
function oneShotEnvelopePath(startX: number, endX: number, fadeInX: number, fadeOutX: number): string {
  const fadeInW = fadeInX - startX;
  const fadeOutW = endX - fadeOutX;
  const level = (x: number) =>
    (fadeInW > 0 ? clamp((x - startX) / fadeInW, 0, 1) : 1) * (fadeOutW > 0 ? clamp((endX - x) / fadeOutW, 0, 1) : 1);

  const xs = [fadeInX, fadeOutX];
  for (let k = 0; k <= ONE_SHOT_STEPS; k++) xs.push(startX + ((endX - startX) * k) / ONE_SHOT_STEPS);
  xs.sort((a, b) => a - b);

  const points = [envelopePoint(startX, 0), ...xs.map((x) => envelopePoint(x, level(x))), envelopePoint(endX, 0)];
  return `M${points.join(" L")} Z`;
}

type MarkerKey = "start" | "end" | "loopStart" | "loopEnd";

// Missing params on old nodes aren't draggable.
export interface SamplerMarkerParams {
  start?: ParamDescriptor;
  end?: ParamDescriptor;
  loopStart?: ParamDescriptor;
  loopEnd?: ParamDescriptor;
}

// Waveform, envelope, playhead and draggable markers.
// Isolated: only this subscribes to samplerPlayback.
// A press away from markers does nothing.
// Peaks arrive already reversed when Reverse is on.
function SamplerWaveformVisualizer({
  nodeId,
  waveform,
  attackMs,
  decayMs,
  sustainLevel,
  releaseMs,
  markers,
  oneShot,
  looping,
  loopFadeMs,
}: {
  nodeId: number;
  waveform: SampleWaveformWindow;
  attackMs: number;
  decayMs: number;
  sustainLevel: number;
  releaseMs: number;
  markers: SamplerMarkerParams;
  oneShot: boolean;
  looping: boolean;
  // 0 unless Loop Fade is active.
  loopFadeMs: number;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const { durationSeconds, minPeaks, maxPeaks } = waveform;

  // `from` skips no-move commits; `offset` prevents snapping.
  const [drag, setDrag] = useState<{ key: MarkerKey; value: number; from: number; offset: number } | null>(null);
  const [hovering, setHovering] = useState(false);
  const valueOf = (key: MarkerKey, fallback: number) =>
    drag?.key === key ? drag.value : (markers[key]?.value ?? fallback);
  const startFraction = clamp(valueOf("start", 0), 0, 1);
  const endFraction = Math.max(startFraction, clamp(valueOf("end", 1), 0, 1));
  // Clamped as SamplerProcessor::processBlock does.
  const loopStartFraction = clamp(valueOf("loopStart", 0), startFraction, endFraction);
  const loopEndFraction = clamp(valueOf("loopEnd", 1), loopStartFraction, endFraction);

  const startX = startFraction * WAVEFORM_WIDTH;
  const endX = endFraction * WAVEFORM_WIDTH;
  const loopStartX = loopStartFraction * WAVEFORM_WIDTH;
  const loopEndX = loopEndFraction * WAVEFORM_WIDTH;

  // Keeps squeezed windows within 0..1.
  const clampMarker = (key: MarkerKey, v: number): number => {
    const bounded = (lo: number, hi: number) => clamp(clamp(v, lo, hi), 0, 1);
    switch (key) {
      case "start":
        return bounded(0, endFraction - MIN_MARKER_GAP);
      case "end":
        return bounded(startFraction + MIN_MARKER_GAP, 1);
      case "loopStart":
        return bounded(startFraction, loopEndFraction - MIN_MARKER_GAP);
      case "loopEnd":
        return bounded(loopStartFraction + MIN_MARKER_GAP, endFraction);
    }
  };

  // Fraction across, view units down.
  const pointerAt = (e: PointerEvent<HTMLCanvasElement>) => {
    const f = pointerFraction(e);
    return { fraction: f.x, y: f.y * WAVEFORM_HEIGHT };
  };

  // Top band picks loop points, rest Start/End.
  // Ties go by side pressed.
  const markerAt = (key: MarkerKey) =>
    key === "start" ? startFraction : key === "end" ? endFraction : key === "loopStart" ? loopStartFraction : loopEndFraction;

  // Stray clicks move nothing.
  const pickMarker = (fraction: number, y: number): MarkerKey | null => {
    const [lo, hi]: [MarkerKey, MarkerKey] = looping && y <= LOOP_HANDLE_BAND ? ["loopStart", "loopEnd"] : ["start", "end"];
    const dLo = Math.abs(fraction - markerAt(lo));
    const dHi = Math.abs(fraction - markerAt(hi));
    const key = dLo < dHi || (dLo === dHi && fraction <= markerAt(lo)) ? lo : hi;
    if (!markers[key] || Math.min(dLo, dHi) * WAVEFORM_WIDTH > MARKER_HIT_RADIUS) return null;
    return key;
  };

  const attackFrac = durationSeconds > 0 ? attackMs / 1000 / durationSeconds : 0;
  const decayFrac = durationSeconds > 0 ? decayMs / 1000 / durationSeconds : 0;
  const releaseFrac = durationSeconds > 0 ? releaseMs / 1000 / durationSeconds : 0;
  const [x1, x2, x3] = envelopeCurveXs(attackFrac, decayFrac, releaseFrac, startX, endX);

  // One-Shot fade edges may overlap.
  const fadeInX = Math.min(endX, startX + clamp(attackFrac, 0, 1) * WAVEFORM_WIDTH);
  const fadeOutX = Math.max(startX, endX - clamp(releaseFrac, 0, 1) * WAVEFORM_WIDTH);

  // Loop Fade zones, mirroring processBlock.
  const loopFadePx = durationSeconds > 0
    ? Math.min((loopFadeMs / 1000 / durationSeconds) * WAVEFORM_WIDTH, (loopEndX - loopStartX) / 2)
    : 0;
  const wrapX = loopStartX + Math.max(0, loopFadePx - loopStartX);

  const envelopePath = oneShot
    ? oneShotEnvelopePath(startX, endX, fadeInX, fadeOutX)
    : classicEnvelopePath(startX, endX, [x1, x2, x3], sustainLevel);

  // Tooltip text, topmost region first.
  const titleAt = (x: number, y: number): string => {
    const inside = (a: number, b: number) => b > a && x >= a && x <= b;
    if (oneShot) {
      if (inside(startX, fadeInX)) return `Fade In: ${formatMs(attackMs)}`;
      if (inside(fadeOutX, endX)) return `Fade Out: ${formatMs(releaseMs)}`;
    } else {
      if (inside(startX, x1)) return `Attack: ${formatMs(attackMs)}`;
      if (inside(x1, x2)) return `Decay: ${formatMs(decayMs)} → Sustain ${formatPercent(sustainLevel)}`;
      if (inside(x2, x3)) return `Sustain: ${formatPercent(sustainLevel)}`;
      if (inside(x3, endX)) return `Release: ${formatMs(releaseMs)}`;
    }
    if (looping && y <= LOOP_HANDLE_BAND && inside(loopStartX, loopEndX))
      return `Loop: ${formatPercent(loopStartFraction)} to ${formatPercent(loopEndFraction)}`;
    if (loopFadePx >= 0.5) {
      if (inside(loopEndX - loopFadePx, loopEndX)) return `Loop Fade: ${formatMs(loopFadeMs)}`;
      if (inside(wrapX - loopFadePx, wrapX)) return "Loop Fade: fade-in material";
    }
    if (x < startX) return `Start: ${formatPercent(startFraction)}`;
    if (x > endX) return `End: ${formatPercent(endFraction)}`;
    return "";
  };

  const setTitle = (e: PointerEvent<HTMLCanvasElement>) => {
    const { fraction, y } = pointerAt(e);
    const t = titleAt(fraction * WAVEFORM_WIDTH, y);
    if (e.currentTarget.title !== t) e.currentTarget.title = t;
  };

  const onPointerDown = (e: PointerEvent<HTMLCanvasElement>) => {
    if (e.button !== 0) return;
    const { fraction, y } = pointerAt(e);
    const key = pickMarker(fraction, y);
    const param = key ? markers[key] : undefined;
    if (!key || !param) return;
    e.stopPropagation();
    e.currentTarget.setPointerCapture(e.pointerId);
    const at = markerAt(key);
    setDrag({ key, value: at, from: at, offset: at - fraction });
  };
  const onPointerMove = (e: PointerEvent<HTMLCanvasElement>) => {
    const { fraction, y } = pointerAt(e);
    const param = drag ? markers[drag.key] : undefined;
    if (!drag || !param) {
      setTitle(e);
      const near = pickMarker(fraction, y) !== null;
      if (near !== hovering) setHovering(near);
      return;
    }
    const value = clampMarker(drag.key, fraction + drag.offset);
    setDrag({ ...drag, value });
    useGraphStore.getState().setParamValueLive(nodeId, param.id, value);
  };
  const onPointerUp = (e: PointerEvent<HTMLCanvasElement>) => {
    const param = drag ? markers[drag.key] : undefined;
    if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
    if (!drag || !param) return;
    // The store is already patched, so no flicker.
    // An unmoved press adds no undo step.
    if (drag.value !== drag.from) void useGraphStore.getState().setParamValue(nodeId, param.id, drag.value);
    setDrag(null);
  };

  // Playhead paints on the live overlay.
  useVisualizerPlayhead(canvasRef, "samplerPlayback", nodeId);

  const draw = ({ ctx, box }: VizDrawArgs) => {
    const X = (v: number) => box.x + (v / WAVEFORM_WIDTH) * box.w;
    const fit = (d: string) => fitPath(d, WAVEFORM_WIDTH, WAVEFORM_HEIGHT, box);
    const p = vizPalette();

    vizZeroLine(ctx, box, box.y + box.h / 2);
    vizWaveform(ctx, box, minPeaks, maxPeaks, { margin: WAVEFORM_MARGIN });
    // Dim outside Start..End.
    vizShade(ctx, box, box.x, X(startX));
    vizShade(ctx, box, X(endX), box.x + box.w);

    if (loopFadePx >= 0.5) {
      ctx.fillStyle = p.markerSoft;
      ctx.globalAlpha = 0.35;
      ctx.fillRect(X(loopEndX - loopFadePx), box.y, X(loopEndX) - X(loopEndX - loopFadePx), box.h);
      ctx.globalAlpha = 0.2;
      ctx.fillRect(X(wrapX - loopFadePx), box.y, X(wrapX) - X(wrapX - loopFadePx), box.h);
      ctx.globalAlpha = 1;
    }

    const env = fit(envelopePath);
    vizShape(ctx, "control", { line: env, area: env }, { fillAlpha: 0.1, edgeAlpha: 0.85 });

    // Dashed with grab tabs, always draggable.
    const tab = (x: number, dir: number, top: boolean) =>
      fit(top ? `M${x} 0 h${6 * dir} l${-6 * dir} 7 z` : `M${x} ${WAVEFORM_HEIGHT} h${6 * dir} l${-6 * dir} -7 z`);
    const strong = drag !== null && (drag.key === "start" || drag.key === "end");
    ctx.fillStyle = p.marker;
    if (markers.start) {
      vizMarker(ctx, box, X(startX), { soft: !strong, dash: [2, 2] });
      ctx.fill(tab(startX, 1, false));
    }
    if (markers.end) {
      vizMarker(ctx, box, X(endX), { soft: !strong, dash: [2, 2] });
      ctx.fill(tab(endX, -1, false));
    }

    if (looping) {
      // Loop span bar with grab tabs.
      vizMarker(ctx, box, X(loopStartX), { soft: true });
      vizMarker(ctx, box, X(loopEndX), { soft: true });
      vizHLine(ctx, { x: X(loopStartX), y: box.y, w: X(loopEndX) - X(loopStartX), h: box.h }, box.y + 1, p.marker);
      ctx.fillStyle = p.marker;
      ctx.fill(tab(loopStartX, 1, true));
      ctx.fill(tab(loopEndX, -1, true));
    }
  };

  return (
    <div>
      <VizCanvas
        ref={canvasRef}
        height={WAVEFORM_HEIGHT}
        hoverLabels={false}
        deps={[minPeaks, maxPeaks, envelopePath, startX, endX, loopStartX, loopEndX, loopFadePx, wrapX, looping, markers, drag]}
        draw={draw}
        className={`nodrag sampler-node__waveform-svg${drag ? " sampler-node__waveform-svg--dragging" : hovering ? " sampler-node__waveform-svg--grab" : ""}`}
        onPointerDown={onPointerDown}
        onPointerMove={onPointerMove}
        onPointerUp={onPointerUp}
        onPointerCancel={onPointerUp}
        onPointerLeave={() => setHovering(false)}
      />
      <WaveformTimes labels={[0, 0.25, 0.5, 0.75, 1].map((t) => formatSeconds(t * durationSeconds))} />
    </div>
  );
}

// Fresh peaks per samplePath, one per device pixel.
function SamplerWaveform({
  nodeId,
  samplePath,
  attackMs,
  decayMs,
  sustainLevel,
  releaseMs,
  markers,
  oneShot,
  looping,
  reversed,
  loopFadeMs,
}: {
  nodeId: number;
  samplePath: string;
  attackMs: number;
  decayMs: number;
  sustainLevel: number;
  releaseMs: number;
  markers: SamplerMarkerParams;
  oneShot: boolean;
  looping: boolean;
  reversed: boolean;
  // 0 unless Loop Fade is active.
  loopFadeMs: number;
}) {
  const waveform = useSampleWaveform(samplePath, reversed);
  if (waveform === null || waveform === "error") {
    return <SampleWaveformStatus state={waveform} height={WAVEFORM_HEIGHT} />;
  }

  return (
    <SamplerWaveformVisualizer
      nodeId={nodeId}
      waveform={waveform}
      attackMs={attackMs}
      decayMs={decayMs}
      sustainLevel={sustainLevel}
      releaseMs={releaseMs}
      markers={markers}
      oneShot={oneShot}
      looping={looping}
      loopFadeMs={loopFadeMs}
    />
  );
}

const TRIGGER_CHOICES = [
  { label: "Trigger", title: "Ignores note-off: always plays through to End." },
  { label: "Gate", title: "Note-off starts the Fade Out." },
] as const;

const MODE_CHOICES = [
  { label: "Classic", title: "Envelope with sustain and optional loop" },
  { label: "One-Shot", title: "Play through with Fade In and Fade Out only" },
] as const;

type TabId = "sample" | "env" | "loop" | "play" | "voice" | "out";

function SamplerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const gainParam = byId(GAIN_PARAM_ID);
  const panParam = byId(PAN_PARAM_ID);
  const attackParam = byId(ATTACK_PARAM_ID);
  const decayParam = byId(DECAY_PARAM_ID);
  const sustainParam = byId(SUSTAIN_PARAM_ID);
  const releaseParam = byId(RELEASE_PARAM_ID);
  const tuneParam = byId(TUNE_PARAM_ID);
  const startParam = byId(START_PARAM_ID);
  const endParam = byId(END_PARAM_ID);
  const loopParam = byId(LOOP_PARAM_ID);
  const oneShotParam = byId(ONE_SHOT_PARAM_ID);
  const gateParam = byId(GATE_PARAM_ID);
  const loopFadeParam = byId(LOOP_FADE_PARAM_ID);
  const loopFadeTimeParam = byId(LOOP_FADE_TIME_PARAM_ID);
  const rootParam = byId(ROOT_PARAM_ID);
  const velocityParam = byId(VELOCITY_PARAM_ID);
  const bendRangeParam = byId(BEND_RANGE_PARAM_ID);
  const loopStartParam = byId(LOOP_START_PARAM_ID);
  const loopEndParam = byId(LOOP_END_PARAM_ID);
  const reverseParam = byId(REVERSE_PARAM_ID);
  const voicesParam = byId(VOICES_PARAM_ID);
  const voiceModeParam = byId(VOICE_MODE_PARAM_ID);
  const glideParam = byId(GLIDE_PARAM_ID);
  const glideModeParam = byId(GLIDE_MODE_PARAM_ID);
  const keyLowParam = byId(KEY_LOW_PARAM_ID);
  const keyHighParam = byId(KEY_HIGH_PARAM_ID);
  const isPoly = Math.round(voiceModeParam?.value ?? 0) === 0;
  const isGlideOff = (glideParam?.value ?? 0) <= 0;

  const attackValue = attackParam?.value ?? 0;
  const decayValue = decayParam?.value ?? 0;
  const sustainValue = sustainParam?.value ?? 1;
  const releaseValue = releaseParam?.value ?? 0;
  const isReversed = (reverseParam?.value ?? 0) >= 0.5;

  // Like Ableton Simpler One-Shot: Fade In/Out only.
  // Hidden params keep their values.
  const isOneShot = (oneShotParam?.value ?? 0) >= 0.5;
  // Fade Time only applies while Loop Fade is on.
  const isLooping = !isOneShot && (loopParam?.value ?? 0) >= 0.5;
  const isLoopFading = isLooping && (loopFadeParam?.value ?? 0) >= 0.5;

  const [tab, chooseTab] = useNodeTab<TabId>("sampler", nodeId, "sample");
  const shownTab: TabId = isOneShot && tab === "loop" ? "sample" : tab;
  const marks = useTabMarks(nodeId, data.params, [
    [START_PARAM_ID, END_PARAM_ID, TUNE_PARAM_ID, REVERSE_PARAM_ID],
    isOneShot ? [ATTACK_PARAM_ID, RELEASE_PARAM_ID, GATE_PARAM_ID] : [ATTACK_PARAM_ID, DECAY_PARAM_ID, SUSTAIN_PARAM_ID, RELEASE_PARAM_ID],
    [LOOP_PARAM_ID, LOOP_START_PARAM_ID, LOOP_END_PARAM_ID, LOOP_FADE_PARAM_ID, LOOP_FADE_TIME_PARAM_ID],
    [ROOT_PARAM_ID, VELOCITY_PARAM_ID, BEND_RANGE_PARAM_ID, KEY_LOW_PARAM_ID, KEY_HIGH_PARAM_ID],
    [VOICE_MODE_PARAM_ID, VOICES_PARAM_ID, GLIDE_PARAM_ID, GLIDE_MODE_PARAM_ID],
    [GAIN_PARAM_ID, PAN_PARAM_ID],
  ]);

  const paramKnobProps = (p: ParamDescriptor) => ({
    nodeId,
    paramId: p.id,
    name: p.name,
    value: p.value,
    rangeStart: p.rangeStart,
    rangeEnd: p.rangeEnd,
    resetValue: p.resetValue,
    stepped: p.stepped,
    logarithmic: p.logarithmic,
    mappedControlPort: p.mappedControlPort,
    kind: data.kind,
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  return (
    <div
      className={`sampler-node node-box ${selected ? "node-box--selected" : ""}`}
    >
      <div className="sampler-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Sampler" />
      </div>

      <div className="sampler-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="tabbed-node__body tabbed-node__body--wide node-box__params">
        <div className="tabbed-node__side">
          {oneShotParam && (
            <ParamChips nodeId={nodeId} param={oneShotParam} options={MODE_CHOICES} look="segment-fill" />
          )}
          {/* Loading rebuilds the node, so hidden here. */}
          {!isOverview && (
            <SamplePicker nodeId={nodeId} samplePath={data.samplePath} sampleFileName={data.sampleFileName} />
          )}

          {data.samplePath ? (
            <SamplerWaveform
              nodeId={nodeId}
              samplePath={data.samplePath}
              attackMs={attackValue}
              decayMs={decayValue}
              sustainLevel={sustainValue}
              releaseMs={releaseValue}
              markers={{ start: startParam, end: endParam, loopStart: loopStartParam, loopEnd: loopEndParam }}
              oneShot={isOneShot}
              looping={isLooping}
              reversed={isReversed}
              loopFadeMs={isLoopFading ? (loopFadeTimeParam?.value ?? 0) : 0}
            />
          ) : (
            <WaveformPlaceholder height={WAVEFORM_HEIGHT}>No sample loaded</WaveformPlaceholder>
          )}
        </div>

        <div className="tabbed-node__main">
          <TabStrip
            size="node"
            tabs={[
              { id: "sample", label: "Sample", title: "Start, End, Tune and Reverse", mark: marks[0] },
              { id: "env", label: isOneShot ? "Fades" : "Env", title: isOneShot ? "Fade In and Fade Out" : "Amp envelope", mark: marks[1] },
              ...(isOneShot ? [] : [{ id: "loop" as const, label: "Loop", title: "Loop points and crossfade", mark: marks[2] }]),
              { id: "play", label: "Play", title: "Root, velocity, bend and key range", mark: marks[3] },
              { id: "voice", label: "Voice", title: "Poly, mono and glide", mark: marks[4] },
              { id: "out", label: "Out", title: "Gain and pan", mark: marks[5] },
            ]}
            value={shownTab}
            onChange={chooseTab}
          />
          <div key={`${shownTab}:${isOneShot}`} className="tabbed-node__panel param-grid" role="tabpanel">
            {shownTab === "sample" && (
              <>
                {startParam && <ParamKnob {...paramKnobProps(startParam)} />}
                {endParam && <ParamKnob {...paramKnobProps(endParam)} />}
                {tuneParam && <ParamKnob {...paramKnobProps(tuneParam)} />}
                {reverseParam && <ParamSwitch nodeId={nodeId} param={reverseParam} title="Play the sample backwards" />}
              </>
            )}
            {shownTab === "env" &&
              (isOneShot ? (
                <>
                  {attackParam && <ParamKnob {...paramKnobProps(attackParam)} name="Fade In" format="ms" />}
                  {releaseParam && <ParamKnob {...paramKnobProps(releaseParam)} name="Fade Out" format="ms" />}
                  {gateParam && <ParamChips nodeId={nodeId} param={gateParam} options={TRIGGER_CHOICES} cell={2} name="Note Off" />}
                </>
              ) : (
                <>
                  {attackParam && <ParamKnob {...paramKnobProps(attackParam)} />}
                  {decayParam && <ParamKnob {...paramKnobProps(decayParam)} />}
                  {sustainParam && <ParamKnob {...paramKnobProps(sustainParam)} />}
                  {releaseParam && <ParamKnob {...paramKnobProps(releaseParam)} />}
                </>
              ))}
            {shownTab === "loop" && (
              <>
                {loopParam && <ParamSwitch nodeId={nodeId} param={loopParam} title="Wrap back to Loop Start at Loop End" />}
                {loopStartParam && <ParamKnob {...paramKnobProps(loopStartParam)} disabled={!isLooping} />}
                {loopEndParam && <ParamKnob {...paramKnobProps(loopEndParam)} disabled={!isLooping} />}
                {loopFadeParam && (
                  <ParamSwitch nodeId={nodeId} param={loopFadeParam} name="X-Fade" title="Crossfade the loop seam to hide the click" />
                )}
                {loopFadeTimeParam && <ParamKnob {...paramKnobProps(loopFadeTimeParam)} disabled={!isLoopFading} />}
              </>
            )}
            {shownTab === "play" && (
              <>
                {rootParam && <ParamKnob {...paramKnobProps(rootParam)} />}
                {velocityParam && <ParamKnob {...paramKnobProps(velocityParam)} />}
                {bendRangeParam && <ParamKnob {...paramKnobProps(bendRangeParam)} />}
                {keyLowParam && <ParamKnob {...paramKnobProps(keyLowParam)} />}
                {keyHighParam && <ParamKnob {...paramKnobProps(keyHighParam)} />}
              </>
            )}
            {shownTab === "voice" && (
              <>
                {voiceModeParam && <ParamKnob {...paramKnobProps(voiceModeParam)} />}
                {voicesParam && <ParamKnob {...paramKnobProps(voicesParam)} disabled={!isPoly} />}
                {glideParam && <ParamKnob {...paramKnobProps(glideParam)} />}
                {glideModeParam && <ParamKnob {...paramKnobProps(glideModeParam)} disabled={isGlideOff} />}
              </>
            )}
            {shownTab === "out" && (
              <>
                {gainParam && <ParamKnob {...paramKnobProps(gainParam)} />}
                {panParam && <ParamKnob {...paramKnobProps(panParam)} />}
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}

export const SamplerNode = memo(SamplerNodeImpl);
