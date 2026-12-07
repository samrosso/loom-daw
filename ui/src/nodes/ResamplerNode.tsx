/**
 * Resampler node: sections, Trigger and a waveform.
 * Live values come from the resamplerStates channel.
 *
 * Capturing draws live buckets; idle draws the section.
 * Only the idle view matches what Trigger plays.
 * So markers draw only there.
 *
 * Param ids are hand-synced with ResamplerProcessor.h.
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
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";

const ARM_PARAM_ID = 1;
const INPUT_GAIN_PARAM_ID = 2;
const PLAY_GAIN_PARAM_ID = 4;
const START_OFFSET_PARAM_ID = 5;
const LOOP_PARAM_ID = 6;
const LENGTH_PARAM_ID = 8;
// Never a knob: the section strip is its UI.
// Exists so MIDI Learn can step through takes.
const SECTION_PARAM_ID = 7;

// ResamplerCaptureProcessor::maxLengthBeats. 0 is Free.
const MAX_LENGTH_BEATS = 64;
const DEFAULT_FIXED_BEATS = 4;
const BEATS_PER_BAR = 4;

// 16rem minus borders and padding leaves 238px.
const WAVE_WIDTH = 236;
const WAVE_HEIGHT = VIZ_HEIGHT.standard;
const SECTION_WAVE_BUCKETS = VIZ_WAVE_BUCKETS; // exceeds device pixels

// Start Offset range from ResamplerProcessor.h.
// Clamped here so setParam never silently clamps.
const START_OFFSET_MIN_MS = -500;
const START_OFFSET_MAX_MS = 500;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function formatBeats(beats: number): string {
  if (!Number.isFinite(beats) || beats <= 0) return "0";
  return beats >= 10 ? beats.toFixed(0) : beats.toFixed(2).replace(/\.?0+$/, "");
}

// Fixed Length counts down, Free counts up.
// Painted on the live overlay while capturing.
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

// Free is 0. In Free the field shows the last fixed length.
function LengthChoice({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  const free = param.value <= 0;
  const lastFixed = useRef(free ? DEFAULT_FIXED_BEATS : param.value);
  if (!free) lastFixed.current = param.value;

  const live = (beats: number) => useGraphStore.getState().setParamValueLive(nodeId, param.id, beats);
  const commit = (beats: number) => {
    live(beats);
    void useGraphStore.getState().setParamValue(nodeId, param.id, beats);
  };

  return (
    <div className="node-box__params">
      <ParamCell name={param.name} span="full">
        <div className="resampler-node__length-row param-chips">
          <button
            type="button"
            title={
              free
                ? "Free: one open-ended segment until you disarm or the transport stops. Click for a fixed length"
                : "No cutting: one open-ended segment until you disarm or the transport stops"
            }
            aria-pressed={free}
            onClick={() => commit(free ? lastFixed.current : 0)}
            className={chipButtonClass(free ? "selected" : "neutral")}
          >
            Free
          </button>
          <LengthField
            className={free ? "resampler-node__length-field--free" : undefined}
            beats={free ? lastFixed.current : param.value}
            onChange={live}
            onCommit={commit}
            min={SIXTEENTH_BEATS}
            max={MAX_LENGTH_BEATS}
          />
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

// Keyed by index and name.
// Renames and deletes shift indices.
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
    // `key` is the real dependency.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [nodeId, key, getResamplerSectionWaveform]);

  return peaks;
}

/**
 * Waveform strip: live capture, else selected section.
 *
 * Fixed Length: box width means one segment.
 * Buckets sweep in; each boundary clears and restarts.
 * Free stretches whatever arrived to full width.
 *
 * Idle: width is the cut Length, Free rounds up to bars.
 * Partial segments visibly stop short.
 * Bars come from the section, not current Length.
 *
 * Overlays: bar line, draggable Start, playhead, play span.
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
  // Buckets and cursors draw directly, never re-rendering.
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

  // Look-back head plus segment, as the backend reads.
  const stripSeconds = preRoll + duration;

  // Beats wide, preferably from the cut Length.
  // So partials look partial.
  // Free rounds up to bars, tolerating sample-count error.
  const sectionBeats = section?.lengthBeats ?? 0;
  const nominalBeats = section?.nominalLengthBeats ?? 0;
  const gridBeats =
    sectionBeats <= 0
      ? 0
      : nominalBeats > 0
        ? nominalBeats
        : Math.max(1, Math.ceil(sectionBeats / BEATS_PER_BAR - 0.02)) * BEATS_PER_BAR;

  // Box width in strip seconds.
  // The look-back head sits before the bar grid.
  // So negative Start Offset has something to point at.
  const nominalSeconds = gridBeats > 0 ? (duration * gridBeats) / sectionBeats : duration;
  const canvasSeconds = gridBeats > 0 ? preRoll + nominalSeconds : stripSeconds;
  const secondsToX = (seconds: number) =>
    canvasSeconds > 0 ? clamp(seconds / canvasSeconds, 0, 1) * WAVE_WIDTH : 0;

  // Inset so edge markers and handle aren't clipped.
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

  // Draws everything that moves, on the overlay.
  // playbackPosition is a fraction of the published buffer.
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
  // Mounts and input changes don't tick.
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [remeasure, invalidate, hasPeaks, capturing, sectionPeaks, showMarkers, canvasSeconds, stripSeconds, bucketsPerSegment]);

  // No empty box: the section strip already explains.
  if (!hasPeaks) {
    if (!capturing) return null;
    return (
      <div className="resampler-node__waveform">
        {/* +2 for the border, keeping height stable. */}
        <div className="waveform-placeholder" style={{ height: WAVE_HEIGHT + 2 }}>
          Capturing…
        </div>
      </div>
    );
  }

  // Idle drawing width; shorter means partial segment.
  const pathWidth = Math.max(1, secondsToX(stripSeconds));

  // Bar lines; idle ones start at the bar line.
  // Dropped once they crowd.
  const tickBeats = capturing ? limitBeats : gridBeats;
  const gridOriginX = capturing ? 0 : secondsToX(preRoll);
  const gridSpan = WAVE_WIDTH - gridOriginX;
  const tickCount = tickBeats > 0 ? Math.ceil(tickBeats / BEATS_PER_BAR - 1e-6) - 1 : 0;
  const barTicks =
    tickCount > 0 && (gridSpan * BEATS_PER_BAR) / tickBeats >= 8
      ? Array.from({ length: tickCount }, (_, i) => gridOriginX + (((i + 1) * BEATS_PER_BAR) / tickBeats) * gridSpan)
      : [];

  const barLineX = showMarkers ? offsetToX(0) : -1;
  const startX = showMarkers ? offsetToX(startOffsetMs) : -1;

  const draw = ({ ctx, box }: VizDrawArgs) => {
    const sx = box.w / WAVE_WIDTH;
    const X = (v: number) => box.x + v * sx;
    const p = vizPalette();
    // Shade what a partial segment doesn't reach.
    if (!capturing && pathWidth < WAVE_WIDTH - 1) vizShade(ctx, box, X(pathWidth), box.x + box.w);
    // The span the next trigger plays.
    if (showMarkers && startX >= 0 && pathWidth > startX) {
      ctx.fillStyle = p.markerSoft;
      ctx.globalAlpha = loop ? 0.3 : 0.15;
      ctx.fillRect(X(startX), box.y, (pathWidth - startX) * sx, box.h);
      ctx.globalAlpha = 1;
    }
    vizZeroLine(ctx, box, box.y + box.h / 2);
    for (const x of barTicks) vizVLine(ctx, box, X(x));
    // Capturing waveforms paint on the overlay instead.
    if (!capturing && sectionPeaks !== null && sectionPeaks.minPeaks.length > 0)
      vizWaveform(ctx, { ...box, w: pathWidth * sx }, sectionPeaks.minPeaks, sectionPeaks.maxPeaks);
    if (showMarkers) {
      // Segment start; left is look-back.
      vizMarker(ctx, box, X(barLineX), { soft: true, dash: [2, 2] });
      // Start Offset and grab handle.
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
                // Commit the preview, or a cancel stays live-only.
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

// Section navigation, jump list and per-section actions.
// Bounds come from sections.length, not the param.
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

  // Selection may be -1 after a delete.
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
          // Rename lives in the right-click menu.
          // Double-click would flicker the list open and shut.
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
          className={chipButtonClass("action")}
          disabled={!current}
          title="Export this section's WAV file"
          onClick={() => void exportResamplerSection(nodeId, selected)}
        >
          Export
        </button>
        {/* Spawns a Sampler, so hidden in Overview. */}
        {!isOverview && (
          <button
            type="button"
            className={chipButtonClass("action")}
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

// "Auto" seeds Start Offset from reported input latency.
// Read at click time; changes only on rewiring.
function AutoOffsetButton({ nodeId }: { nodeId: number }) {
  const getResamplerAutoStartOffset = useGraphStore((s) => s.getResamplerAutoStartOffset);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);

  return (
    <button
      type="button"
      className={chipButtonClass("action")}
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

  // Only slow-changing values are React state.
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

      {lengthParam && <LengthChoice nodeId={nodeId} param={lengthParam} />}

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
        {/* An action in a cell, aligned with knobs. */}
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
