/**
 * The Sampler node — M10 polish. A MIDI-triggered, polyphonic sample-
 * playback instrument (Source/Nodes/SamplerProcessor.h): one MIDI In port
 * (wire a PianoRollNode's MIDI Out into it, same as a plugin instrument),
 * one stereo Audio Out, and twenty always-exposed params (Gain/Pan/Loop/
 * Loop Fade/Fade Time/One-Shot/Gate/Tune/Start/End/Attack/Decay/Sustain/
 * Release, plus Reverse in the Sample group's title, Root/Velocity/Bend
 * Range in Play, and Loop Start/Loop End in Loop). Start, End and the loop
 * points also drag straight on the waveform (SamplerWaveformVisualizer).
 * One-Shot is a switch in the Sample group that swaps whole
 * sections (Envelope + Loop vs Fades with a
 * Trigger/Gate switch) instead of greying knobs out; Loop/Loop Fade/Gate
 * are chips. The continuous ones are knobs, the same way DeviceNode.tsx's
 * native nodes are — reuses ParamKnob/PortRow
 * directly rather than duplicating their drag-vs-settle/handle-rendering
 * logic. Start and End (both 0..1) bound the play window as fractions of the
 * loaded sample: a triggered voice begins at Start and, at End, either wraps
 * back to Start (Loop on) or frees itself (Loop off).
 *
 * "Load Sample…" opens SamplePicker (SamplePicker.tsx), the sidebar's
 * Files tree cut down to audio, shared with GranularNode.tsx.
 *
 * SamplerWaveform (below the picker) is a static min/max-peaks visualizer —
 * background waveform, a live ADSR envelope curve drawn over it, a time
 * ruler, and a live playhead — modeled directly on LfoNode.tsx's
 * LfoVisualizer (same VizCanvas-in-a-node shape, same color-by-
 * signal-kind convention: audio here vs. control there). Unlike the LFO's
 * periodic phase [0,1), waveform peaks are fetched once via
 * getSampleWaveformWindow(samplePath, 0, 0, VIZ_WAVE_BUCKETS) whenever
 * `samplePath` changes rather than derived analytically, since real sample
 * audio (unlike a synthesized LFO shape) has no formula to draw from. See
 * ProjectController::getSampleWaveformWindow's own comment for why this is a
 * plain re-decode-from-disk call, not a push event. The live playhead *is*
 * pushed (bridge.onSamplerPlayback, ~30Hz),
 * same push-only pattern ppqPosition/lfoPhases/edgeLevels already use.
 *
 * The envelope curve itself (envelopePath()) follows the mode. Classic:
 * the ADSR shape — Attack ramps up linearly from the Start point, Decay
 * curves down to the Sustain level right after, Sustain holds flat, and
 * Release curves back to zero ending at the End point — the "Attack
 * anchored to time 0, Release anchored to the sample's own end" convention
 * this visualizer had before Decay/Sustain existed, with time 0 and the
 * sample's end now standing in for the Start and End knob positions
 * (Sustain itself has no fixed on-screen duration — a real held note can
 * run far longer or shorter than the sample itself — so it's simply
 * whatever's left between Decay's end and Release's start, clamped to never
 * go negative if Attack+Decay+Release together exceed the Start-to-End
 * window). Decay/Release use exponentialFall(), the same curve
 * SamplerProcessor.cpp renders. One-Shot: Fade In times Fade Out, both
 * linear, the Fade Out ending exactly at End — what the engine actually
 * plays there, not a convention.
 */
import { memo, useEffect, useMemo, useRef, useState, type PointerEvent } from "react";
import type { NodeProps } from "@xyflow/react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { useGraphStore, type LoomNode } from "@/store";
import { useVisualizerPlayhead } from "@/nodes/visualizerPlayhead";
import { NodeTitle, ParamGroup, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { VizCanvas, type VizDrawArgs } from "@/lib/viz/VizCanvas";
import { fitPath, vizHLine, vizMarker, vizShade, vizShape, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, VIZ_WAVE_BUCKETS, vizPalette } from "@/lib/viz/vizStyle";
import { useIsOverview } from "@/OverviewContext";
import { clamp } from "@/nodes/pianoRollShared";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { SamplePicker } from "@/nodes/SamplePicker";
import type { ParamDescriptor, PortDescriptor, SampleWaveformWindow } from "@/types";
import { formatMs, formatPercent, formatSeconds } from "@/lib/format";

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Source/Nodes/SamplerProcessor.h's own constexpr ids, hand-synced — same
// "no shared schema" precedent LfoNode.tsx's own param-id constants note.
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

// The smallest gap a marker drag leaves between neighbours, as a fraction.
const MIN_MARKER_GAP = 0.005;
// While looping, a press in this top band (viewBox units) drags the loop
// points; below it, Start and End.
const LOOP_HANDLE_BAND = 14;
// How close (viewBox units) a press must land to a marker to grab it.
const MARKER_HIT_RADIUS = 8;

const WAVEFORM_WIDTH = 232;
const WAVEFORM_HEIGHT = VIZ_HEIGHT.standard;
const WAVEFORM_MARGIN = 2; // keeps a full-amplitude peak off the frame's edge

// Maps an envelope level (0 = silent, 1 = full) to a y-coordinate spanning
// the visualizer's *entire* height — unlike the waveform, which maps a
// bipolar [-1, 1] sample around the centerline, an ADSR
// level is unipolar [0, 1] and the classic "ADSR trapezoid" convention
// draws it bottom (silent) to top (full), not straddling a centerline.
function envelopeY(level: number): number {
  return WAVEFORM_HEIGHT - WAVEFORM_MARGIN - clamp(level, 0, 1) * (WAVEFORM_HEIGHT - 2 * WAVEFORM_MARGIN);
}

// The three x-positions (in [startX, endX]) where the curve changes
// direction: Attack peaks at x1, Decay bottoms out at the Sustain level by
// x2, and Sustain holds flat until x3 where Release begins (measured back
// from `endX` — see this file's module comment for why Release's *position*
// is a convention, not a measured fact, same as before Decay/Sustain
// existed). Attack begins at `startX` (the Start knob's pixel position), not
// 0 — a triggered voice's envelope starts when the note fires, which in
// sample-space is the Start point — and Release ends at `endX`, the End
// knob's pixel position. Each clamped against the previous so a window too
// short for Attack+Decay+Release to fit never produces a curve that doubles
// back on itself — startX <= x1 <= x2 <= x3 <= endX always.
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

// Mirrors SamplerProcessor.cpp's exponentialFall() exactly: 1 at u=0,
// exactly 0 at u=1 — the curve Classic mode's Decay and Release follow.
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

// Starts at the Start point (startX) and ends at the End point (endX), both
// at envelope level 0, so "Z" closes the shape with a straight bottom edge
// — one path serves as both the filled area and its own outline stroke.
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

// One-Shot: linear Fade In from Start times linear Fade Out into End, the
// same product SamplerProcessor renders. Sampled, with both corners added
// exactly, so overlapping fades still draw their real peak.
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

// The four draggable markers' params. Any may be missing on a node whose
// descriptor predates it, in which case it isn't draggable.
export interface SamplerMarkerParams {
  start?: ParamDescriptor;
  end?: ParamDescriptor;
  loopStart?: ParamDescriptor;
  loopEnd?: ParamDescriptor;
}

// The waveform's own canvas: background peaks (lib/viz's shared waveform,
// audio-colored like this node's Audio Out port, same as LfoNode's
// control-colored curve matches its Control Out), the live ADSR envelope
// curve traced over it (see envelopeCurveXs/envelopeY above), and a live playhead.
// Isolated as its own component (like LfoVisualizer) so it's the only part
// of this node subscribing to the 30Hz samplerPlayback tick.
//
// Start, End and, while looping, Loop Start and Loop End are draggable
// straight on the waveform: a press near a marker in the top band grabs
// the nearer loop point, lower down the nearer of Start and End, and a
// press away from every marker does nothing. Same live-then-commit pair
// ParamKnob uses, so a drag is heard at once and undoes in one step.
// With Reverse on the peaks are drawn reversed, since every marker is
// measured on the reversed sample (SamplerProcessor.h).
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
  reversed,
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
  reversed: boolean;
  // 0 whenever Loop Fade isn't actually active.
  loopFadeMs: number;
}) {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const { durationSeconds } = waveform;
  const minPeaks = useMemo(() => (reversed ? [...waveform.minPeaks].reverse() : waveform.minPeaks), [waveform, reversed]);
  const maxPeaks = useMemo(() => (reversed ? [...waveform.maxPeaks].reverse() : waveform.maxPeaks), [waveform, reversed]);

  // `from` is the param's value at press time, so a click that never moves
  // commits nothing; `offset` keeps the marker where it was grabbed instead
  // of snapping its line to the pointer.
  const [drag, setDrag] = useState<{ key: MarkerKey; value: number; from: number; offset: number } | null>(null);
  const [hovering, setHovering] = useState(false);
  const valueOf = (key: MarkerKey, fallback: number) =>
    drag?.key === key ? drag.value : (markers[key]?.value ?? fallback);
  const startFraction = clamp(valueOf("start", 0), 0, 1);
  const endFraction = Math.max(startFraction, clamp(valueOf("end", 1), 0, 1));
  // Clamped inside Start..End exactly as SamplerProcessor::processBlock
  // clamps them, so the drawn loop is the one that plays.
  const loopStartFraction = clamp(valueOf("loopStart", 0), startFraction, endFraction);
  const loopEndFraction = clamp(valueOf("loopEnd", 1), loopStartFraction, endFraction);

  const startX = startFraction * WAVEFORM_WIDTH;
  const endX = endFraction * WAVEFORM_WIDTH;
  const loopStartX = loopStartFraction * WAVEFORM_WIDTH;
  const loopEndX = loopEndFraction * WAVEFORM_WIDTH;

  // The outer clamp keeps a squeezed window (End knob at 0, say) from
  // committing a value outside the param's 0..1 range.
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

  // Pointer position as a fraction across and in view units down.
  const pointerAt = (e: PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    return {
      fraction: clamp((e.clientX - rect.left) / rect.width, 0, 1),
      y: ((e.clientY - rect.top) / rect.height) * WAVEFORM_HEIGHT,
    };
  };

  // The top band moves the loop points, where their tabs are, and the rest
  // moves Start and End, where theirs are. Loop Start often sits right on
  // Start, so nearest-marker alone couldn't tell them apart. Within a pair,
  // the nearer marker wins; on a tie, the side of it the press landed on.
  const markerAt = (key: MarkerKey) =>
    key === "start" ? startFraction : key === "end" ? endFraction : key === "loopStart" ? loopStartFraction : loopEndFraction;

  // Only a press within MARKER_HIT_RADIUS of the picked marker grabs it, so
  // a stray click on the waveform never moves anything.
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

  // One-Shot's Fade In/Fade Out edges, each free to overlap the other.
  const fadeInX = Math.min(endX, startX + clamp(attackFrac, 0, 1) * WAVEFORM_WIDTH);
  const fadeOutX = Math.max(startX, endX - clamp(releaseFrac, 0, 1) * WAVEFORM_WIDTH);

  // Loop Fade's two zones, mirroring SamplerProcessor::processBlock: the
  // fade-out heading into Loop End, and the fade-in material leading up to
  // the wrap point (pushed past Loop Start by whatever it can't supply
  // before it).
  const loopFadePx = durationSeconds > 0
    ? Math.min((loopFadeMs / 1000 / durationSeconds) * WAVEFORM_WIDTH, (loopEndX - loopStartX) / 2)
    : 0;
  const wrapX = loopStartX + Math.max(0, loopFadePx - loopStartX);

  const envelopePath = oneShot
    ? oneShotEnvelopePath(startX, endX, fadeInX, fadeOutX)
    : classicEnvelopePath(startX, endX, [x1, x2, x3], sustainLevel);

  // What a canvas tooltip says at a point (view units), topmost region first,
  // in the order the regions are drawn.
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
    // setParamValueLive already patched the store, so dropping the local
    // override now doesn't flicker back, same as DrumKitNode's pads. A
    // press that never moved leaves no undo step.
    if (drag.value !== drag.from) void useGraphStore.getState().setParamValue(nodeId, param.id, drag.value);
    setDrag(null);
  };

  // The playhead is painted on the live overlay over this static canvas.
  useVisualizerPlayhead(canvasRef, "samplerPlayback", nodeId);

  const draw = ({ ctx, box }: VizDrawArgs) => {
    const X = (v: number) => box.x + (v / WAVEFORM_WIDTH) * box.w;
    const fit = (d: string) => fitPath(d, WAVEFORM_WIDTH, WAVEFORM_HEIGHT, box);
    const p = vizPalette();

    vizZeroLine(ctx, box, box.y + box.h / 2);
    vizWaveform(ctx, box, minPeaks, maxPeaks, { margin: WAVEFORM_MARGIN });
    // The skipped head and the tail past End, dimmed so Start and End read at a glance.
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

    // Start and End: dashed, told apart from the solid playhead, each with a
    // grab tab on the bottom edge pointing into the play window. Always
    // drawn, since they're draggable even at 0 and 1.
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
      // The looped span, as a bar along the top edge with a grab tab at
      // each end, so Loop on reads at a glance even with X-Fade off.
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
      <div className="sampler-node__waveform-times">
        {[0, 0.25, 0.5, 0.75, 1].map((t) => (
          <span key={t}>{formatSeconds(t * durationSeconds)}</span>
        ))}
      </div>
    </div>
  );
}

// Fetches peaks fresh whenever `samplePath` changes (a new sample was
// loaded) — see getSampleWaveformWindow's own doc comment for why this
// isn't cached/pushed. Whole file at VIZ_WAVE_BUCKETS, enough buckets that
// every device pixel of the node gets its own min/max. `samplePath` is required here; the call site below only
// renders this once a sample is actually loaded.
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
  // 0 whenever Loop Fade isn't actually active.
  loopFadeMs: number;
}) {
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  const [waveform, setWaveform] = useState<SampleWaveformWindow | "error" | null>(null);

  useEffect(() => {
    let cancelled = false;
    setWaveform(null);
    void getSampleWaveformWindow(samplePath, 0, 0, VIZ_WAVE_BUCKETS).then((wf) => {
      if (!cancelled) setWaveform(wf.ok ? wf : "error");
    });
    return () => {
      cancelled = true;
    };
  }, [samplePath, getSampleWaveformWindow]);

  if (waveform === "error") {
    return (
      <div
        className="waveform-placeholder"
        style={{ height: WAVEFORM_HEIGHT + 2 }}
      >
        Waveform unavailable
      </div>
    );
  }

  if (!waveform) {
    return (
      <div
        className="waveform-placeholder"
        style={{ height: WAVEFORM_HEIGHT + 2 }}
      >
        Loading waveform…
      </div>
    );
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
      reversed={reversed}
      loopFadeMs={loopFadeMs}
    />
  );
}

function commitParam(nodeId: number, paramId: number, v: number) {
  const graph = useGraphStore.getState();
  graph.setParamValueLive(nodeId, paramId, v);
  void graph.setParamValue(nodeId, paramId, v);
}

// A 0/1 param as a two-choice segmented switch: choices[0] is value 0.
export function ParamSwitch({
  nodeId,
  param,
  choices,
  variant,
}: {
  nodeId: number;
  param: ParamDescriptor;
  choices: readonly [{ label: string; title: string }, { label: string; title: string }];
  variant?: "mode";
}) {
  const on = param.value >= 0.5 ? 1 : 0;
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="sampler-node__learn-wrap">
      <div className={`sampler-node__switch${variant ? ` sampler-node__switch--${variant}` : ""}`}>
        {choices.map((c, i) => (
          <button
            key={c.label}
            type="button"
            title={c.title}
            onClick={() => on !== i && commitParam(nodeId, param.id, i)}
            className={chipButtonClass(on === i ? "selected" : "neutral")}
          >
            {c.label}
          </button>
        ))}
      </div>
    </MidiLearnMenu>
  );
}

// A 0/1 param as one on/off chip.
export function ParamToggle({ nodeId, param, label, title }: { nodeId: number; param: ParamDescriptor; label: string; title: string }) {
  const on = param.value >= 0.5;
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="sampler-node__learn-wrap">
      <button
        type="button"
        title={title}
        aria-pressed={on}
        onClick={() => commitParam(nodeId, param.id, on ? 0 : 1)}
        className={chipButtonClass(on ? "selected" : "neutral")}
      >
        {label}
      </button>
    </MidiLearnMenu>
  );
}

const TRIGGER_CHOICES = [
  { label: "Trigger", title: "Ignores note-off: always plays through to End." },
  { label: "Gate", title: "Note-off starts the Fade Out." },
] as const;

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

  const attackValue = attackParam?.value ?? 0;
  const decayValue = decayParam?.value ?? 0;
  const sustainValue = sustainParam?.value ?? 1;
  const releaseValue = releaseParam?.value ?? 0;
  const isReversed = (reverseParam?.value ?? 0) >= 0.5;

  // One-Shot mirrors Ableton Simpler's One-Shot mode (SamplerProcessor.h):
  // no ADSR, just Fade In (the Attack param) and Fade Out (the Release param,
  // ending at End). The checkbox swaps whole sections rather than greying
  // controls out: off shows Envelope + Loop, One-Shot shows Fades with
  // its Trigger/Gate switch. Hidden params keep their values underneath.
  const isOneShot = (oneShotParam?.value ?? 0) >= 0.5;
  // Loop Fade only acts on a looping Classic voice; Fade Time only while
  // Loop Fade itself is on.
  const isLooping = !isOneShot && (loopParam?.value ?? 0) >= 0.5;
  const isLoopFading = isLooping && (loopFadeParam?.value ?? 0) >= 0.5;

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

      {/* Overview panel: loading a sample rebuilds this node's own
          waveform/params entirely — hidden outright, same "Sample picker
          ... hidden" row PluginDeviceNode.tsx's PluginPicker suppression
          mirrors. */}
      {!isOverview && (
        <div className="sampler-node__picker-wrap node-box__params">
          <SamplePicker nodeId={nodeId} samplePath={data.samplePath} sampleFileName={data.sampleFileName} />
        </div>
      )}

      {data.samplePath && (
        <div className="sampler-node__waveform-wrap node-box__params">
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
        </div>
      )}

      <div className="sampler-node__params node-box__params">
        <ParamGroup
          title="Sample"
          extra={
            reverseParam && (
              <ParamToggle nodeId={nodeId} param={reverseParam} label="Reverse" title="Play the sample backwards" />
            )
          }
        >
          {startParam && <ParamKnob {...paramKnobProps(startParam)} />}
          {endParam && <ParamKnob {...paramKnobProps(endParam)} />}
          {tuneParam && <ParamKnob {...paramKnobProps(tuneParam)} />}
          {oneShotParam && <ParamKnob {...paramKnobProps(oneShotParam)} />}
        </ParamGroup>

        <ParamGroup title="Play">
          {rootParam && <ParamKnob {...paramKnobProps(rootParam)} />}
          {velocityParam && <ParamKnob {...paramKnobProps(velocityParam)} />}
          {bendRangeParam && <ParamKnob {...paramKnobProps(bendRangeParam)} />}
        </ParamGroup>

        {isOneShot ? (
          <ParamGroup
            title="Fades"
            extra={gateParam && <ParamSwitch nodeId={nodeId} param={gateParam} choices={TRIGGER_CHOICES} />}
          >
            {attackParam && <ParamKnob {...paramKnobProps(attackParam)} name="Fade In" format="ms" />}
            {releaseParam && <ParamKnob {...paramKnobProps(releaseParam)} name="Fade Out" format="ms" />}
          </ParamGroup>
        ) : (
          <>
            <ParamGroup title="Envelope">
              {attackParam && <ParamKnob {...paramKnobProps(attackParam)} />}
              {decayParam && <ParamKnob {...paramKnobProps(decayParam)} />}
              {sustainParam && <ParamKnob {...paramKnobProps(sustainParam)} />}
              {releaseParam && <ParamKnob {...paramKnobProps(releaseParam)} />}
            </ParamGroup>

            <ParamGroup
              title="Loop"
              extra={
                <>
                  {loopParam && (
                    <ParamToggle nodeId={nodeId} param={loopParam} label="Loop" title="Wrap back to Loop Start at Loop End" />
                  )}
                  {isLooping && loopFadeParam && (
                    <ParamToggle
                      nodeId={nodeId}
                      param={loopFadeParam}
                      label="X-Fade"
                      title="Crossfade the loop seam to hide the click"
                    />
                  )}
                </>
              }
            >
              {isLooping && loopStartParam && <ParamKnob {...paramKnobProps(loopStartParam)} />}
              {isLooping && loopEndParam && <ParamKnob {...paramKnobProps(loopEndParam)} />}
              {isLoopFading && loopFadeTimeParam && (
                <ParamKnob {...paramKnobProps(loopFadeTimeParam)} />
              )}
            </ParamGroup>
          </>
        )}

        <ParamGroup title="Output">
          {gainParam && <ParamKnob {...paramKnobProps(gainParam)} />}
          {panParam && <ParamKnob {...paramKnobProps(panParam)} />}
        </ParamGroup>
      </div>
    </div>
  );
}

export const SamplerNode = memo(SamplerNodeImpl);
