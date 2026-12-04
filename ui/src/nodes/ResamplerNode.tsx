/**
 * The Resampler node — bespoke component (not DeviceNode's generic path),
 * same "live, time-varying readout a generic params list can't express"
 * reasoning RecorderNode.tsx already established, plus section navigation, a
 * momentary Trigger button, and a waveform with draggable Start Offset that
 * DeviceNode has no way to express either. See the removed spec 2026-09-01-resampler-node-design (git history).
 *
 * Param ids below are Source/Nodes/ResamplerProcessor.h's own constexpr
 * ids (capture: 1-3 and 8, playback: 4-7), hand-synced (no shared schema —
 * see AGENTS.md's ui/src/types.ts gotcha). Armed/capturing/elapsed/meter/
 * section-count/selection/playback-position values come from the live store's
 * `resamplerStates` channel (bridge.onResamplerStateUpdate, ~30Hz) rather
 * than the params array — see RecorderNode.tsx's own comment for why this
 * readout is meant to be self-contained.
 *
 * The waveform shows TWO different things depending on what the node is
 * doing, and that split is deliberate: while a capture is in flight it draws
 * the live publish-by-count buckets streaming out of the capture processor
 * (live store's resamplerWaveforms channel); the rest of the time it draws the SELECTED
 * section decoded back off disk (bridge.getResamplerSectionWaveform). Only
 * the second one describes what a Trigger would actually play, which is why
 * the markers (bar line, Start Offset, playhead, loop span) are drawn over
 * that one only — a live capture has no finished duration for them to be
 * positioned against yet.
 */
import { memo, useCallback, useEffect, useLayoutEffect, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { LiveText } from "@/live/overlay/LiveText";
import { insideBorder } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, nodeStateChannelSource } from "@/nodes/meterShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { VizCanvas, type VizDrawArgs } from "@/lib/viz/VizCanvas";
import { fitPath, vizMarker, vizShade, vizVLine, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, VIZ_WAVE_BUCKETS, vizPalette } from "@/lib/viz/vizStyle";
import { clamp } from "@/nodes/pianoRollShared";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor, PortDescriptor, ResamplerSection } from "@/types";
import { formatSeconds } from "@/lib/format";

const ARM_PARAM_ID = 1;
const INPUT_GAIN_PARAM_ID = 2;
const PLAY_GAIN_PARAM_ID = 4;
const START_OFFSET_PARAM_ID = 5;
const LOOP_PARAM_ID = 6;
const LENGTH_PARAM_ID = 8;
// Never rendered as a knob — the section strip below IS this param's UI. It
// exists on the descriptor so MIDI Learn's jump path has a stepped target,
// which is what lets a hardware knob or pad step through takes live during a
// resampling pass (the design spec's own reason for making it a param at
// all). Reached by right-clicking the section label.
const SECTION_PARAM_ID = 7;

// Compact chip labels + the long-form tooltip each one gets. Kept short
// because both rows have to fit the node's own width without wrapping into a
// second line — the full meaning rides the title attribute instead.
const LENGTH_CHOICES = [
  { label: "Free", title: "No cutting — one open-ended segment that runs until you disarm or the transport stops" },
  { label: "1", title: "Cut a new segment every bar, for as long as you stay armed" },
  { label: "2", title: "Cut a new segment every 2 bars, for as long as you stay armed" },
  { label: "4", title: "Cut a new segment every 4 bars, for as long as you stay armed" },
  { label: "8", title: "Cut a new segment every 8 bars, for as long as you stay armed" },
  { label: "16", title: "Cut a new segment every 16 bars, for as long as you stay armed" },
];

// The drawing area fills the row: 16rem minus the node's own border and the
// row's padding leaves 238px, minus the shared visualizer frame's 1px
// border on each side. Same box as SamplerNode's own waveform.
const WAVE_WIDTH = 236;
const WAVE_HEIGHT = VIZ_HEIGHT.standard;
const SECTION_WAVE_BUCKETS = VIZ_WAVE_BUCKETS; // more than the box has device pixels

// Start Offset's own declared range (ResamplerProcessor.h) — the drag
// handler clamps against this directly rather than the param descriptor's
// rangeStart/rangeEnd so a drag can never produce a value setParam would
// silently clamp to something else underneath it.
const START_OFFSET_MIN_MS = -500;
const START_OFFSET_MAX_MS = 500;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function formatBeats(beats: number): string {
  if (!Number.isFinite(beats) || beats <= 0) return "0";
  return beats >= 10 ? beats.toFixed(0) : beats.toFixed(2).replace(/\.?0+$/, "");
}

// A fixed Length counts DOWN (how much is left of the segment being cut
// right now) and Free counts UP (how much you have so far) — the number
// that's actually actionable in each case. Only mounted while capturing and
// painted on the live overlay. The span is a flex item that already has a
// width, so the text lines up the way it did.
function ElapsedBeatsLabel({ nodeId, limitBeats }: { nodeId: number; limitBeats: number }) {
  return (
    <LiveText
      className="rec-elapsed rec-elapsed--amber resampler-node__elapsed"
      kind="resampler.elapsed"
      sources={[{ channel: "resamplerStates", key: nodeId }]}
      text={() => {
        const elapsedBeats = liveStore.get("resamplerStates", nodeId)?.elapsedBeats ?? 0;
        return limitBeats > 0
          ? `${formatBeats(Math.max(0, limitBeats - elapsedBeats))} to cut`
          : `${formatBeats(elapsedBeats)} beats`;
      }}
      widthEm={0}
      flexible
    />
  );
}

function ArmButton({
  nodeId,
  armed,
  capturing,
  limitBeats,
}: {
  nodeId: number;
  armed: boolean;
  capturing: boolean;
  limitBeats: number;
}) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);

  return (
    <>
      <RecordArmButton
        state={recordArmState(armed, capturing)}
        accent="amber"
        title={armed ? "Disarm" : "Arm for capture — recording begins immediately and is cut at every Length boundary"}
        onClick={() => {
          const v = armed ? 0 : 1;
          setParamValueLive(nodeId, ARM_PARAM_ID, v);
          void setParamValue(nodeId, ARM_PARAM_ID, v);
        }}
      >
        {capturing ? "Capturing" : armed ? "Armed" : "Arm"}
      </RecordArmButton>
      {capturing && <ElapsedBeatsLabel nodeId={nodeId} limitBeats={limitBeats} />}
    </>
  );
}

// A stepped param as a row of chips, in a control zone of its own. The
// name sits above, as on every other cell.
function ChipRow({
  nodeId,
  param,
  label,
  choices,
}: {
  nodeId: number;
  param: ParamDescriptor;
  label: string;
  choices: { label: string; title: string }[];
}) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const choice = Math.round(param.value);

  return (
    <div className="node-box__params">
      <ParamCell name={label} span="full">
        <div className="param-chips">
          {choices.map((c, i) => (
            <button
              key={c.label}
              type="button"
              title={c.title}
              onClick={() => {
                setParamValueLive(nodeId, param.id, i);
                void setParamValue(nodeId, param.id, i);
              }}
              className={chipButtonClass(choice === i ? "selected" : "neutral")}
            >
              {c.label}
            </button>
          ))}
        </div>
      </ParamCell>
    </div>
  );
}

function LoopToggle({ nodeId, loopParam }: { nodeId: number; loopParam: ParamDescriptor }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const on = loopParam.value >= 0.5;

  return (
    <button
      type="button"
      title={on ? "Loop on — wraps back to Start Offset at the section end" : "Loop off — plays once"}
      onClick={() => {
        const v = on ? 0 : 1;
        setParamValueLive(nodeId, loopParam.id, v);
        void setParamValue(nodeId, loopParam.id, v);
      }}
      className={chipButtonClass(on ? "selected" : "neutral")}
    >
      Loop
    </button>
  );
}

function TriggerButton({ nodeId, disabled }: { nodeId: number; disabled: boolean }) {
  const [isDown, setIsDown] = useState(false);
  const triggerResamplerPlayback = useGraphStore((s) => s.triggerResamplerPlayback);

  function press(down: boolean) {
    setIsDown((was) => {
      if (was === down) return was;
      void triggerResamplerPlayback(nodeId, down);
      return down;
    });
  }

  return (
    <button
      type="button"
      disabled={disabled}
      title={
        disabled
          ? "Nothing to audition — record or select a section first"
          : "Hold to audition the selected section — bypasses undo, never persisted"
      }
      className={`resampler-node__trigger ${chipButtonClass(isDown ? "selected" : "neutral")}`}
      onPointerDown={(e) => {
        if (disabled) return;
        e.stopPropagation();
        (e.currentTarget as Element).setPointerCapture?.(e.pointerId);
        press(true);
      }}
      onPointerUp={() => press(false)}
      onPointerLeave={() => press(false)}
      onPointerCancel={() => press(false)}
    >
      Trigger
    </button>
  );
}

// The selected section's decoded peaks, refetched whenever the node points at
// a different section (or a capture finishes and appends a new one). Keyed by
// section index AND name so a rename/delete that shifts indices around still
// invalidates — the backend resolves by index, so a stale fetch would
// otherwise keep drawing the section that used to be at that position.
function useSectionWaveform(nodeId: number, index: number, section: ResamplerSection | undefined) {
  const getResamplerSectionWaveform = useGraphStore((s) => s.getResamplerSectionWaveform);
  const [peaks, setPeaks] = useState<{ minPeaks: number[]; maxPeaks: number[] } | null>(null);
  const key = section ? `${index}:${section.name}:${section.durationSeconds}` : "";

  useEffect(() => {
    if (!section || index < 0) {
      setPeaks(null);
      return;
    }

    let cancelled = false;
    void getResamplerSectionWaveform(nodeId, index, SECTION_WAVE_BUCKETS).then((w) => {
      if (cancelled) return;
      setPeaks(w.ok ? { minPeaks: w.minPeaks, maxPeaks: w.maxPeaks } : null);
    });
    return () => {
      cancelled = true;
    };
    // `key` is the real dependency — see this hook's own comment.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [nodeId, key, getResamplerSectionWaveform]);

  return peaks;
}

/**
 * The waveform strip. Live capture buckets while capturing; the selected
 * section's decoded envelope otherwise.
 *
 * While capturing at a fixed Length the box is a SEGMENT-LENGTH-WIDE CANVAS:
 * the backend publishes exactly waveformBucketsPerSegment buckets per
 * segment, so the buckets that have arrived so far occupy their true
 * fraction of the width and the drawing sweeps left to right across a box
 * whose full width always means "one segment". At every Length boundary the
 * backend bumps its waveform generation, the accumulator clears, and the new
 * segment starts drawing over the previous one's picture. Length = Free has
 * no segment to normalise against, so it falls back to stretching whatever
 * has arrived to full width.
 *
 * Once idle the strip shows the selected SECTION on a canvas of exactly the
 * same kind: the section's own musical length rounded up to whole bars sets
 * what the full width means, so browsing between segments keeps one stable
 * bars-wide box rather than restretching each one to fill it. A whole
 * segment fills the canvas; a partial one — the head before the first
 * boundary, the tail after the last — visibly stops short, which is the
 * point: a stretched partial is indistinguishable from a whole segment. The
 * bar count comes from the SECTION, never from the current Length param, so
 * switching Length to browse does not redraw everything already recorded at
 * a fraction of its width.
 *
 * That canvas is overlaid with:
 *
 * - the BAR LINE (where the segment's own musical start sits — everything
 *   left of it is the look-back allowance that exists purely so a negative
 *   Start Offset has real audio to reach back into, and the origin the bar
 *   grid counts from),
 * - the START marker, draggable, which is the Start Offset param,
 * - the live PLAYHEAD while a voice is sounding,
 * - the region that will actually play, shaded.
 */
function WaveformPanel({
  nodeId,
  capturing,
  section,
  sectionIndex,
  startOffsetMs,
  loop,
  limitBeats,
  bucketsPerSegment,
}: {
  nodeId: number;
  capturing: boolean;
  section: ResamplerSection | undefined;
  sectionIndex: number;
  startOffsetMs: number;
  loop: boolean;
  limitBeats: number;
  bucketsPerSegment: number;
}) {
  // Whether live buckets exist is React state; the buckets themselves, the
  // capture cursor and the playhead are written straight onto the SVG by the
  // draw below, so neither a capture's bucket stream nor the playback
  // position re-renders this panel.
  const hasLive = useLiveSelector("resamplerWaveforms", nodeId, (w) => (w?.minPeaks.length ?? 0) > 0);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const sectionPeaks = useSectionWaveform(nodeId, sectionIndex, section);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const [dragging, setDragging] = useState(false);

  const duration = section?.durationSeconds ?? 0;
  const preRoll = section?.preRollSeconds ?? 0;
  const showMarkers = !capturing && section !== undefined && duration > 0;

  const hasPeaks = capturing ? hasLive : sectionPeaks !== null && sectionPeaks.minPeaks.length > 0;

  // How much of the session file the decoded peaks actually cover: the
  // look-back head, then the segment itself. Matches the window
  // ProjectController::getResamplerSectionWaveform reads.
  const stripSeconds = preRoll + duration;

  // How many bars wide the idle canvas is. Preferably the Length the segment
  // was being CUT at rather than the length it came out at: a trailing
  // partial of 2.4 bars cut at 4 belongs in a 4-bar box, stopping 60% of the
  // way across, not in a 3-bar box that makes it look nearly whole. Free
  // (and anything saved before that length was carried) has no such number,
  // and falls back to the segment's own size rounded up to whole bars — a
  // hair under a whole bar still counting as that bar, since durationSeconds
  // comes from a sample count and an exact bar lands on 3.9999 beats about
  // as often as 4.0001. Loom has no time signature, so a bar is 4 beats here
  // exactly as in ResamplerProcessor.cpp's own lengthChoiceBeats table.
  const sectionBeats = section?.lengthBeats ?? 0;
  const nominalBeats = section?.nominalLengthBeats ?? 0;
  const sectionBars =
    sectionBeats <= 0
      ? 0
      : nominalBeats > 0
        ? Math.max(1, Math.round(nominalBeats / 4))
        : Math.max(1, Math.ceil(sectionBeats / 4 - 0.02));

  // What the whole box width means, in seconds of the strip. duration /
  // sectionBeats is this section's own beat, so this needs no separate
  // tempo, and sectionBars is only ever non-zero when that division is
  // safe. The look-back head stays IN FRONT of the bar grid rather than
  // being cropped away — a negative Start Offset has to have something to
  // point at — which is why the grid below starts at the bar line rather
  // than at x = 0.
  const nominalSeconds = sectionBars > 0 ? (duration * sectionBars * 4) / sectionBeats : duration;
  const canvasSeconds = sectionBars > 0 ? preRoll + nominalSeconds : stripSeconds;
  const secondsToX = (seconds: number) =>
    canvasSeconds > 0 ? clamp(seconds / canvasSeconds, 0, 1) * WAVE_WIDTH : 0;

  // Marker positions are inset by half a stroke at each edge so a marker
  // sitting exactly at 0 (which is where the bar line lands whenever the
  // pre-roll ring was empty at the capture start — arming before the
  // transport rolled) still draws a full-width line instead of a half-clipped
  // one, and so the Start handle's triangle never pokes outside the viewBox.
  const markerInset = 4;
  const offsetToX = (ms: number) =>
    clamp(secondsToX(preRoll + ms / 1000), markerInset, WAVE_WIDTH - markerInset);

  const commitFromClientX = useCallback(
    (clientX: number, commit: boolean) => {
      const rect = canvasRef.current?.getBoundingClientRect();
      if (!rect || canvasSeconds <= 0) return;

      const fraction = clamp((clientX - rect.left) / rect.width, 0, 1);
      const ms = clamp((fraction * canvasSeconds - preRoll) * 1000, START_OFFSET_MIN_MS, START_OFFSET_MAX_MS);
      setParamValueLive(nodeId, START_OFFSET_PARAM_ID, ms);
      if (commit) void setParamValue(nodeId, START_OFFSET_PARAM_ID, ms);
    },
    [canvasSeconds, preRoll, nodeId, setParamValue, setParamValueLive]
  );

  // Draws everything that moves. Capturing: the envelope of the live buckets
  // (as a fraction of one segment) and the cursor at its right edge. Idle: the
  // playhead while a voice is sounding. playbackPosition is a fraction of the
  // PUBLISHED buffer (the look-back head plus the segment), not of the canvas —
  // see ResamplerPlaybackProcessor::getCurrentPlaybackFraction.
  //
  // On the live overlay, over the static canvas, which holds the section's
  // waveform and every marker.
  const drawn = useRef(0);
  const { invalidate, remeasure } = useLiveSlot({
    kind: "resampler.waveform",
    sources: [
      { channel: "resamplerStates", key: nodeId },
      { channel: "resamplerWaveforms", key: nodeId },
    ],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      if (box.w <= 0) return;
      const sx = box.w / WAVE_WIDTH;
      if (capturing) {
        const peaks = liveStore.get("resamplerWaveforms", nodeId);
        if (!peaks || peaks.minPeaks.length === 0) return;
        drawn.current = peaks.minPeaks.length;
        const liveFraction = bucketsPerSegment > 0 ? clamp(peaks.minPeaks.length / bucketsPerSegment, 0, 1) : 1;
        const width = Math.max(1, box.w * liveFraction);
        vizWaveform(ctx, { ...box, w: width }, peaks.minPeaks, peaks.maxPeaks, { signal: "capture" });
        if (bucketsPerSegment > 0) vizMarker(ctx, box, box.x + width);
      } else if (showMarkers) {
        const position = liveStore.get("resamplerStates", nodeId)?.playbackPosition ?? -1;
        drawn.current = position;
        if (position < 0) return;
        const x = clamp(secondsToX(clamp(position, 0, 1) * stripSeconds), 0.5, WAVE_WIDTH - 0.5);
        vizMarker(ctx, box, box.x + x * sx, { width: 1.5 });
      }
    },
    debug: () => drawn.current,
  });
  // The canvas mounts, and the inputs to the drawing change, without a tick.
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [remeasure, invalidate, hasPeaks, capturing, sectionPeaks, showMarkers, canvasSeconds, stripSeconds, bucketsPerSegment]);

  // Nothing to draw and nothing being captured: render no strip at all
  // rather than an empty box. The section strip below already says what to do
  // about it, and two placeholders stacked on top of each other saying the
  // same thing is worse than one.
  if (!hasPeaks) {
    if (!capturing) return null;
    return (
      <div className="resampler-node__waveform">
        {/* +2 for the frame's own border, so the box keeps its height once
            the first buckets arrive. */}
        <div className="waveform-placeholder" style={{ height: WAVE_HEIGHT + 2 }}>
          Capturing…
        </div>
      </div>
    );
  }

  // How much of the canvas the drawing occupies. Idle, that is the decoded
  // strip as a fraction of the bars-wide canvas, and anything short of the full
  // width means less than a whole segment. (Capturing, the draw above works it
  // out from the buckets that have arrived.)
  const pathWidth = Math.max(1, secondsToX(stripSeconds));

  // Bar subdivisions, so the box reads as a musical length rather than an
  // anonymous strip. Capturing they span the whole box, since no look-back
  // head is drawn; idle they start at the bar line, which is where the
  // segment's own bar 1 begins. Dropped entirely once they would crowd
  // closer than a few pixels — a long Free take can run to dozens of bars.
  const gridBars = capturing ? (limitBeats > 0 ? Math.round(limitBeats / 4) : 0) : sectionBars;
  const gridOriginX = capturing ? 0 : secondsToX(preRoll);
  const gridSpan = WAVE_WIDTH - gridOriginX;
  const barTicks =
    gridBars > 1 && gridSpan / gridBars >= 8
      ? Array.from({ length: gridBars - 1 }, (_, i) => gridOriginX + ((i + 1) / gridBars) * gridSpan)
      : [];

  const barLineX = showMarkers ? offsetToX(0) : -1;
  const startX = showMarkers ? offsetToX(startOffsetMs) : -1;

  const draw = ({ ctx, box }: VizDrawArgs) => {
    const sx = box.w / WAVE_WIDTH;
    const X = (v: number) => box.x + v * sx;
    const p = vizPalette();
    // The part of the bars-wide canvas this segment does not reach. Only
    // ever visible for a partial — the head before the first boundary, the
    // tail after the last — and making that obvious at a glance is the whole
    // reason the canvas is a fixed musical width.
    if (!capturing && pathWidth < WAVE_WIDTH - 1) vizShade(ctx, box, X(pathWidth), box.x + box.w);
    // The span that will actually sound on the next trigger: from the Start
    // marker to the section end (or round and round, if Loop, a brighter tint).
    if (showMarkers && startX >= 0 && pathWidth > startX) {
      ctx.fillStyle = p.markerSoft;
      ctx.globalAlpha = loop ? 0.3 : 0.15;
      ctx.fillRect(X(startX), box.y, (pathWidth - startX) * sx, box.h);
      ctx.globalAlpha = 1;
    }
    vizZeroLine(ctx, box, box.y + box.h / 2);
    for (const x of barTicks) vizVLine(ctx, box, X(x));
    // Idle, the section's waveform is static. Capturing, it and the cursor
    // are painted on the live overlay instead.
    if (!capturing && sectionPeaks !== null && sectionPeaks.minPeaks.length > 0)
      vizWaveform(ctx, { ...box, w: pathWidth * sx }, sectionPeaks.minPeaks, sectionPeaks.maxPeaks);
    if (showMarkers) {
      // This segment's own start: audio left of it is the look-back head.
      vizMarker(ctx, box, X(barLineX), { soft: true, dash: [2, 2] });
      // Start Offset, with its grab handle on the top edge.
      vizMarker(ctx, box, X(startX));
      ctx.fillStyle = p.marker;
      ctx.fill(fitPath(`M${startX - 4},0 L${startX + 4},0 L${startX},6 Z`, WAVE_WIDTH, WAVE_HEIGHT, box));
    }
  };

  return (
    <div className="resampler-node__waveform">
      <VizCanvas
        ref={canvasRef}
        height={WAVE_HEIGHT}
        hoverLabels={false}
        deps={[capturing, pathWidth, showMarkers, startX, barLineX, loop, barTicks.join(","), sectionPeaks]}
        draw={draw}
        title={
          showMarkers
            ? "Start Offset: drag to move the playback start, double-click to reset to the bar line. The dashed line is this segment's own start."
            : undefined
        }
        className={showMarkers ? "nodrag resampler-node__waveform-svg--draggable" : undefined}
        onPointerDown={
          showMarkers
            ? (e) => {
                if (e.button !== 0) return;
                e.stopPropagation();
                e.currentTarget.setPointerCapture?.(e.pointerId);
                setDragging(true);
                commitFromClientX(e.clientX, false);
              }
            : undefined
        }
        onPointerMove={dragging ? (e) => commitFromClientX(e.clientX, false) : undefined}
        onPointerUp={
          dragging
            ? (e) => {
                setDragging(false);
                commitFromClientX(e.clientX, true);
              }
            : undefined
        }
        onPointerCancel={
          dragging
            ? () => {
                setDragging(false);
                // Commits the last previewed offset, so a cancelled drag is
                // not left as a live-only value outside undo and save.
                const param = useGraphStore
                  .getState()
                  .nodes.find((n) => Number(n.id) === nodeId)
                  ?.data.params.find((p) => p.id === START_OFFSET_PARAM_ID);
                if (param) void setParamValue(nodeId, START_OFFSET_PARAM_ID, param.value);
              }
            : undefined
        }
        onDoubleClick={
          showMarkers
            ? (e) => {
                e.stopPropagation();
                setParamValueLive(nodeId, START_OFFSET_PARAM_ID, 0);
                void setParamValue(nodeId, START_OFFSET_PARAM_ID, 0);
              }
            : undefined
        }
      />
    </div>
  );
}

// Section navigation: Prev/Next, the current section's own name (double-click
// to rename), a drop-down of every section for jumping straight to one
// without stepping, and the per-section actions.
//
// Bounds come from `sections.length` directly (the authoritative array), not
// the Section param's own range — that range exists so MIDI Learn's jump path
// has something to target (see GraphModel::setResamplerSections).
function SectionStrip({
  nodeId,
  sections,
  selected,
}: {
  nodeId: number;
  sections: ResamplerSection[];
  selected: number;
}) {
  const setResamplerSection = useGraphStore((s) => s.setResamplerSection);
  const deleteResamplerSection = useGraphStore((s) => s.deleteResamplerSection);
  const renameResamplerSection = useGraphStore((s) => s.renameResamplerSection);
  const exportResamplerSection = useGraphStore((s) => s.exportResamplerSection);
  const convertResamplerToSampler = useGraphStore((s) => s.convertResamplerToSampler);
  const isOverview = useIsOverview();
  const midiLearnState = useGraphStore((s) => s.midiLearnState);
  const startMidiLearn = useGraphStore((s) => s.startMidiLearn);
  const cancelMidiLearn = useGraphStore((s) => s.cancelMidiLearn);
  const [isEditing, setIsEditing] = useState(false);
  const [listOpen, setListOpen] = useState(false);
  const [localName, setLocalName] = useState("");

  const isMidiLearningSection =
    midiLearnState.active &&
    midiLearnState.targetNodeId === nodeId &&
    midiLearnState.targetParamId === SECTION_PARAM_ID;

  if (sections.length === 0) {
    return (
      <div className="resampler-node__section-strip resampler-node__section-strip--empty">
        No sections yet — arm and roll the transport
      </div>
    );
  }

  // -1 ("nothing selected") can survive a delete that emptied the selection,
  // so every readout below has to tolerate it rather than index blindly.
  const current = selected >= 0 && selected < sections.length ? sections[selected] : undefined;
  const positionLabel = current ? `${selected + 1}/${sections.length}` : `-/${sections.length}`;

  function commitName() {
    setIsEditing(false);
    if (current && localName.trim() && localName.trim() !== current.name) {
      void renameResamplerSection(nodeId, selected, localName.trim());
    }
  }

  return (
    <div className="resampler-node__section-strip">
      <div className="resampler-node__section-nav">
        <button
          type="button"
          className={chipButtonClass("neutral", "resampler-node__section-nav-button")}
          title="Previous section"
          disabled={selected <= 0}
          onClick={() => void setResamplerSection(nodeId, selected - 1)}
        >
          &lsaquo;
        </button>

        {isEditing ? (
          <input
            type="text"
            className="nodrag field-input resampler-node__section-rename-input"
            value={localName}
            onChange={(e) => setLocalName(e.target.value)}
            onBlur={commitName}
            onKeyDown={(e) => {
              if (e.key === "Enter") e.currentTarget.blur();
              if (e.key === "Escape") setIsEditing(false);
            }}
            autoFocus
          />
        ) : (
          // Rename and MIDI Learn both live in this label's right-click menu
          // rather than on the label itself: a left click opens the section
          // list, and a double-click-to-rename on the same element fired that
          // toggle twice on its way through, so the list flickered open and
          // shut before the rename field appeared.
          <RadixContextMenu.Root>
            <RadixContextMenu.Trigger asChild>
              <button
                type="button"
                className="nodrag resampler-node__section-label"
                title={`${current?.name ?? "nothing selected"} — click for the full list, right-click to rename or MIDI Learn`}
                onClick={() => setListOpen((v) => !v)}
              >
                <span className="resampler-node__section-index">{positionLabel}</span>
                <span className="resampler-node__section-name">{current?.name ?? "none"}</span>
                {isMidiLearningSection && (
                  <span className="midi-learn-dot" title="Listening for MIDI…" />
                )}
              </button>
            </RadixContextMenu.Trigger>
            <RadixContextMenu.Portal>
              <RadixContextMenu.Content className="device-node__context-menu popup-surface popup-menu">
                <RadixContextMenu.Item
                  disabled={!current}
                  onSelect={() => {
                    setListOpen(false);
                    setLocalName(current?.name ?? "");
                    setIsEditing(true);
                  }}
                  className="device-node__context-menu-item popup-surface__item"
                >
                  Rename
                </RadixContextMenu.Item>
                <RadixContextMenu.Item
                  onSelect={() => {
                    if (isMidiLearningSection) void cancelMidiLearn();
                    else void startMidiLearn(nodeId, SECTION_PARAM_ID);
                  }}
                  className="device-node__context-menu-item popup-surface__item"
                >
                  {isMidiLearningSection ? "Cancel MIDI Learn" : "MIDI Learn"}
                </RadixContextMenu.Item>
              </RadixContextMenu.Content>
            </RadixContextMenu.Portal>
          </RadixContextMenu.Root>
        )}

        <button
          type="button"
          className={chipButtonClass("neutral", "resampler-node__section-nav-button")}
          title="Next section"
          disabled={selected >= sections.length - 1}
          onClick={() => void setResamplerSection(nodeId, selected + 1)}
        >
          &rsaquo;
        </button>
      </div>

      {listOpen && (
        <div className="nodrag resampler-node__section-list">
          {sections.map((s, i) => (
            <button
              key={`${i}:${s.name}`}
              type="button"
              title={`${formatSeconds(s.durationSeconds)} · ${formatBeats(s.lengthBeats)} beats @ ${s.sourceBpm.toFixed(0)} BPM`}
              className={`resampler-node__section-list-item ${
                i === selected ? "resampler-node__section-list-item--active" : ""
              }`}
              onClick={() => {
                setListOpen(false);
                void setResamplerSection(nodeId, i);
              }}
            >
              <span className="resampler-node__section-list-index">{i + 1}</span>
              <span className="truncate-fill resampler-node__section-list-name">{s.name}</span>
              <span className="resampler-node__section-list-meta">{formatSeconds(s.durationSeconds)}</span>
            </button>
          ))}
        </div>
      )}

      {current && (
        <div className="resampler-node__section-meta">
          {formatSeconds(current.durationSeconds)} · {formatBeats(current.lengthBeats)} beats
          {current.sourceBpm > 0 ? ` @ ${current.sourceBpm.toFixed(0)}` : ""}
        </div>
      )}

      <div className="resampler-node__section-actions">
        <button
          type="button"
          className={`${chipButtonClass("neutral")}`}
          disabled={!current}
          title="Export this section's WAV file"
          onClick={() => void exportResamplerSection(nodeId, selected)}
        >
          Export
        </button>
        {/* Spawns a whole new Sampler node — structural, so it never renders
            in the Overview panel (the removed spec 2026-08-28-overview-panel-design (git history)'s "What the context
            suppresses"). Export/Delete/rename/Prev/Next/Trigger all stay:
            they are node-local and exactly the kind of live control the
            panel exists to put within reach. */}
        {!isOverview && (
          <button
            type="button"
            className={`${chipButtonClass("neutral")}`}
            disabled={!current}
            title="Copy to a new Sampler node, keeping this Resampler intact"
            onClick={() => void convertResamplerToSampler(nodeId, false)}
          >
            To Sampler
          </button>
        )}
        <button
          type="button"
          className={`${chipButtonClass("danger")}`}
          disabled={!current}
          title="Delete this section (the WAV file stays on disk)"
          onClick={() => void deleteResamplerSection(nodeId, selected)}
        >
          Delete
        </button>
      </div>
    </div>
  );
}

// The design spec's "Auto" button: seeds Start Offset from the graph's own
// reported latency at this node's Audio In, which is the number the user is
// compensating for in the overwhelmingly common case (a resample pass through
// a latent plugin chain lands that far after the bar line it was supposed to
// start on). Reads the live figure at click time rather than polling —
// nothing about it changes except when the graph is rewired.
function AutoOffsetButton({ nodeId }: { nodeId: number }) {
  const getResamplerAutoStartOffset = useGraphStore((s) => s.getResamplerAutoStartOffset);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);

  return (
    <button
      type="button"
      className={`${chipButtonClass("neutral")}`}
      title="Set Start Offset from the measured latency of everything feeding Audio In"
      onClick={() => {
        void getResamplerAutoStartOffset(nodeId).then((ms) => {
          setParamValueLive(nodeId, START_OFFSET_PARAM_ID, ms);
          void setParamValue(nodeId, START_OFFSET_PARAM_ID, ms);
        });
      }}
    >
      Auto
    </button>
  );
}

function ResamplerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  // The slow-changing part of the push is React state; elapsed beats, level and
  // playback position change every tick and are drawn imperatively by the
  // children that show them, so a tick re-renders nothing here.
  const { armed, capturing, overran, limitBeats, bucketsPerSegment } = useLiveSelector(
    "resamplerStates",
    nodeId,
    (s) => ({
      armed: s?.armed ?? false,
      capturing: s?.capturing ?? false,
      overran: s?.overran ?? false,
      limitBeats: s?.limitBeats ?? 0,
      bucketsPerSegment: s?.waveformBucketsPerSegment ?? 0,
    }),
    (a, b) =>
      a.armed === b.armed &&
      a.capturing === b.capturing &&
      a.overran === b.overran &&
      a.limitBeats === b.limitBeats &&
      a.bucketsPerSegment === b.bucketsPerSegment
  );

  const sections = data.resamplerSections ?? [];
  const selectedSection = data.resamplerSelectedSection ?? -1;
  const currentSection =
    selectedSection >= 0 && selectedSection < sections.length ? sections[selectedSection] : undefined;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const inputGainParam = byId(INPUT_GAIN_PARAM_ID);
  const lengthParam = byId(LENGTH_PARAM_ID);
  const playGainParam = byId(PLAY_GAIN_PARAM_ID);
  const startOffsetParam = byId(START_OFFSET_PARAM_ID);
  const loopParam = byId(LOOP_PARAM_ID);

  return (
    <div
      className={`resampler-node node-box ${
        selected ? "node-box--selected" : capturing ? "resampler-node--capturing" : ""
      }`}
    >
      <div className="resampler-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Resampler" />
      </div>

      <div className="resampler-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="rec-arm-row">
        <ArmButton
          nodeId={nodeId}
          armed={armed}
          capturing={capturing}
          limitBeats={limitBeats}
        />
        {overran && (
          <span
            className="resampler-node__overrun"
            title="The capture ring lapped before it could be written to disk — some recorded audio was lost"
          >
            Overrun
          </span>
        )}
      </div>

      {lengthParam && <ChipRow nodeId={nodeId} param={lengthParam} label="Bars" choices={LENGTH_CHOICES} />}

      <div className="resampler-node__meter">
        <ChannelDbMeter
          source={nodeStateChannelSource("resamplerStates", nodeId)}
          disabledTitle={armed ? undefined : "Arm to capture — level still reflects the live input"}
          className="resampler-node__meter-inner"
        />
      </div>

      <WaveformPanel
        nodeId={nodeId}
        capturing={capturing}
        section={currentSection}
        sectionIndex={selectedSection}
        startOffsetMs={startOffsetParam?.value ?? 0}
        loop={(loopParam?.value ?? 0) >= 0.5}
        limitBeats={limitBeats}
        bucketsPerSegment={bucketsPerSegment}
      />

      <SectionStrip nodeId={nodeId} sections={sections} selected={selectedSection} />

      <div className="resampler-node__footer node-box__params">
        {inputGainParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={inputGainParam.id}
            name={inputGainParam.name}
            value={inputGainParam.value}
            rangeStart={inputGainParam.rangeStart}
            rangeEnd={inputGainParam.rangeEnd}
            resetValue={inputGainParam.resetValue}
            stepped={inputGainParam.stepped}
            logarithmic={inputGainParam.logarithmic}
            mappedControlPort={inputGainParam.mappedControlPort}
            kind="resampler"
            exposedToGroup={inputGainParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {playGainParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={playGainParam.id}
            name={playGainParam.name}
            value={playGainParam.value}
            rangeStart={playGainParam.rangeStart}
            rangeEnd={playGainParam.rangeEnd}
            resetValue={playGainParam.resetValue}
            stepped={playGainParam.stepped}
            logarithmic={playGainParam.logarithmic}
            mappedControlPort={playGainParam.mappedControlPort}
            kind="resampler"
            exposedToGroup={playGainParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {startOffsetParam && (
            <ParamKnob
              nodeId={nodeId}
              paramId={startOffsetParam.id}
              name={startOffsetParam.name}
              value={startOffsetParam.value}
              rangeStart={startOffsetParam.rangeStart}
              rangeEnd={startOffsetParam.rangeEnd}
              resetValue={startOffsetParam.resetValue}
              stepped={startOffsetParam.stepped}
              logarithmic={startOffsetParam.logarithmic}
              mappedControlPort={startOffsetParam.mappedControlPort}
              kind="resampler"
              exposedToGroup={startOffsetParam.exposedToGroup}
              canExposeToGroup={data.parentGroupId !== 0}
            />
        )}
        {/* An action, not a param: sets Start from measured latency. A cell so
            it sits on the same row as the three knobs. */}
        {startOffsetParam && (
          <ParamCell name="Latency">
            <AutoOffsetButton nodeId={nodeId} />
          </ParamCell>
        )}

        <div className="resampler-node__transport-row">
          {loopParam && <LoopToggle nodeId={nodeId} loopParam={loopParam} />}
          <TriggerButton nodeId={nodeId} disabled={currentSection === undefined} />
        </div>
      </div>
    </div>
  );
}

export const ResamplerNode = memo(ResamplerNodeImpl);
