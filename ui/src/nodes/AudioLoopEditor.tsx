/**
 * Audio Loop tracks, edited like Arrangement lanes.
 * Docked, it has its own header, ruler and playhead.
 * Embedded in the Arrangement, only track rows render.
 *
 * Gestures and keys match the Arrangement.
 * A clip has no id: ClipKey is its identity.
 * Re-key the selection after any commit that moves clips.
 * Every edit is one setAudioLoopTracks undo step.
 */
import { memo, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { DRAG_SAMPLE_PATH_MIME_TYPE } from "@/Palette";
import { clamp } from "@/lib/math";
import { isTextEntry } from "@/lib/textEntry";
import {
  AUDIO_LOOP_SONG_MAX_BEATS,
  audioLoopClipColour,
  audioLoopClipId,
  audioLoopClipName,
  audioLoopContentEndBeats,
  audioLoopTrackColour,
  audioLoopTrackName,
  effectiveStretchSecondsPerBeat,
  useAudioLoopInArrangement,
  useClipWaveform,
  useVisibleClipSpan,
  useWholeFileWaveforms,
  type WaveformState,
} from "@/nodes/audioLoopShared";
import {
  clampFadeIn,
  clampFadeOut,
  clipEdits,
  commonValue,
  editClips,
  landAudioClips,
  MAX_CLIPS_PER_TRACK,
  MIN_CLIP_LENGTH_BEATS,
  type ClipEdit,
  type ClipEditContext,
} from "@/nodes/audioLoopClipEdits";
import { AudioLoopClipInspector } from "@/nodes/AudioLoopClipInspector";
import { waveformEnvelopePath } from "@/lib/waveform";
import { Select } from "@/lib/Select";
import { solveTensionForValue } from "@/nodes/curveLfoShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DockHeader, DockFieldLabel, DockSeparator } from "@/dock/dockSlots";
import { AUDIO_LOOP_STRETCH_MODES, type AudioLoopClipDescriptor, type AudioLoopTrackDescriptor } from "@/types";
// Arrangement pieces, so both views match.
import { ArrangementMenu, type ArrangementMenuItem } from "@/arrangement/ArrangementMenu";
import { RenameInput } from "@/lib/RenameInput";
import { RulerTicks, TimeGrid } from "@/arrangement/ArrangementRuler";
import { beginGesture } from "@/arrangement/gesture";
import {
  AUDIO_LOOP_TRACK_HEIGHT,
  barCeil,
  barNumberAt,
  buildTempoMap,
  formatClock,
  formatPosition,
  setSnap,
  setSongEnd,
  SNAP_OPTIONS,
  snapGrid,
  tempoPointsInEffect,
} from "@/arrangement/arrangementMath";
import { CLIP_LABEL_MIN_PX, LABEL_WIDTH, RULER_ROW_PX, ZOOM_STEP } from "@/arrangement/timelineLayout";

const BASE_PX_PER_BEAT = 28;
const TAIL_BEATS = 16;     // keeps the End flag grabbable.
const EDGE_GRAB_PX = 5;    // .arrangement-clip__edge.
const DEFAULT_NEW_CLIP_LENGTH_BEATS = 4.0; // matches AudioLoopClipDescriptor::lengthBeats in C++.
const CLIP_WAVEFORM_VIEWBOX = 100; // arbitrary, preserveAspectRatio="none" stretches it.
// Drag pixels for a full fade curve sweep, as Knob.tsx.
const FADE_CURVE_DRAG_RANGE_PX = 150;

const ZOOM_MIN = 0.25;
const ZOOM_MAX = 32; // like the Arrangement's deepest zoom

// "fade-*" drags set lengths, "fade-*-curve" bend curves.
type DragMode = "move" | "resize-start" | "resize-end" | "fade-in" | "fade-out" | "fade-in-curve" | "fade-out-curve";
type FadeDragMode = Extract<DragMode, "fade-in" | "fade-out" | "fade-in-curve" | "fade-out-curve">;

// Identity captured at drag start, never updated mid-drag.
type ClipKey = { trackIndex: number; startBeat: number; samplePath: string };

function sameClipKey(clip: AudioLoopClipDescriptor, trackIndex: number, key: ClipKey): boolean {
  return trackIndex === key.trackIndex && clip.startBeat === key.startBeat && clip.samplePath === key.samplePath;
}

function clipKey(trackIndex: number, clip: AudioLoopClipDescriptor): ClipKey {
  return { trackIndex, startBeat: clip.startBeat, samplePath: clip.samplePath };
}

function clipKeyId(key: ClipKey): string {
  return audioLoopClipId(key.trackIndex, key);
}

// Live preview of one dragged clip.
// Keyed by origin identity, so lookups use the start.
// trackIndex differs from key's only for cross-lane moves.
// duplicate: the original stays drawn, a ghost moves.
type ClipDragPreview = { key: ClipKey; clip: AudioLoopClipDescriptor; mode: DragMode; trackIndex: number; duplicate: boolean };

// Whole-file duration, or null while unresolved.
function resolvedDuration(wf: WaveformState | undefined): number | null {
  return wf && wf !== "loading" && wf !== "error" ? wf.durationSeconds : null;
}

// Mirrors fadeShape() in AudioLoopProcessor.cpp.
// Unclamped, unlike the render. Used to seed drags.
function fadeGainAt(t: number, y0: number, y1: number, curve: number): number {
  const control = (y0 + y1) / 2 + curve;
  const oneMinusT = 1 - t;
  return oneMinusT * oneMinusT * y0 + 2 * t * oneMinusT * control + t * t * y1;
}

// SVG path of a fade wedge, in viewbox units.
// y is display space: 0 is top, full gain.
// Q traces the same Bezier as fadeGainAt exactly.
function fadeWedgePath(edge: "in" | "out", lengthBeats: number, fadeBeats: number, curve: number): string | null {
  if (fadeBeats <= 0 || lengthBeats <= 0) return null;
  const frac = clamp(fadeBeats / lengthBeats, 0, 1);
  const fadeX = frac * CLIP_WAVEFORM_VIEWBOX;
  const y0 = edge === "in" ? 0 : 1;
  const y1 = edge === "in" ? 1 : 0;
  const controlGain = (y0 + y1) / 2 + curve;
  const controlY = (1 - controlGain) * CLIP_WAVEFORM_VIEWBOX;

  if (edge === "in") {
    const controlX = fadeX / 2;
    // Fade-in wedge: shaded below the curve.
    return `M0,${CLIP_WAVEFORM_VIEWBOX} Q${controlX.toFixed(2)},${controlY.toFixed(2)} ${fadeX.toFixed(2)},0 L${fadeX.toFixed(2)},${CLIP_WAVEFORM_VIEWBOX} Z`;
  }
  const startX = CLIP_WAVEFORM_VIEWBOX - fadeX;
  const controlX = startX + fadeX / 2;
  // Mirror of the fade-in wedge.
  return `M${startX.toFixed(2)},0 Q${controlX.toFixed(2)},${controlY.toFixed(2)} ${CLIP_WAVEFORM_VIEWBOX},${CLIP_WAVEFORM_VIEWBOX} L${startX.toFixed(2)},${CLIP_WAVEFORM_VIEWBOX} Z`;
}

// Splits a clip at beat x. Fades stay outer.
// B's source offset advances at the clip's stretch rate.
// Reversed clips need no special case.
// Null when a half would be too short.
function splitClipAt(
  c: AudioLoopClipDescriptor,
  x: number,
  secondsPerBeat: number
): [AudioLoopClipDescriptor, AudioLoopClipDescriptor] | null {
  const clipEnd = c.startBeat + c.lengthBeats;
  if (x - c.startBeat < MIN_CLIP_LENGTH_BEATS || clipEnd - x < MIN_CLIP_LENGTH_BEATS) return null;
  const stretchSpb = effectiveStretchSecondsPerBeat(c, secondsPerBeat);
  const a: AudioLoopClipDescriptor = { ...c, lengthBeats: x - c.startBeat, fadeOutBeats: 0 };
  const b: AudioLoopClipDescriptor = {
    ...c,
    startBeat: x,
    lengthBeats: clipEnd - x,
    sourceOffsetSeconds: c.sourceOffsetSeconds + (x - c.startBeat) * stretchSpb,
    fadeInBeats: 0,
  };
  return [a, b];
}

// Resolves selection ids into current clips.
function clipsForIds(tracks: AudioLoopTrackDescriptor[], ids: Set<string>): { trackIndex: number; clip: AudioLoopClipDescriptor }[] {
  const result: { trackIndex: number; clip: AudioLoopClipDescriptor }[] = [];
  tracks.forEach((t, trackIndex) => {
    t.clips.forEach((c) => {
      if (ids.has(clipKeyId(clipKey(trackIndex, c)))) result.push({ trackIndex, clip: c });
    });
  });
  return result;
}

// A menu on a selected clip acts on the selection.
// Otherwise on that clip, leaving the selection alone.
// Computed at render time, never via setSelectedIds.
function effectiveClipTargets(
  tracks: AudioLoopTrackDescriptor[],
  selectedIds: Set<string>,
  target: { trackIndex: number; key: ClipKey }
): { trackIndex: number; clip: AudioLoopClipDescriptor }[] {
  const targetId = clipKeyId(target.key);
  if (selectedIds.has(targetId)) return clipsForIds(tracks, selectedIds);
  const clip = tracks[target.trackIndex]?.clips.find((c) => sameClipKey(c, target.trackIndex, target.key));
  return clip ? [{ trackIndex: target.trackIndex, clip }] : [];
}

// One clip, drawn like an Arrangement clip.
// `rendered` is drawn, `original` is its identity.
const ClipBody = memo(function ClipBody({
  original,
  rendered,
  trackIndex,
  color,
  isSelected,
  lifted,
  renaming,
  pxPerBeat,
  secondsPerBeat,
  fileDurationSeconds,
  onDragStart,
  onFadeDragStart,
  onContextMenu,
  onRenameStart,
  onRename,
}: {
  original: AudioLoopClipDescriptor;
  rendered: AudioLoopClipDescriptor;
  trackIndex: number;
  color: string;
  isSelected: boolean;
  // Floats above others while dragged.
  lifted: boolean;
  // onRename(null) cancels.
  renaming: boolean;
  pxPerBeat: number;
  secondsPerBeat: number;
  fileDurationSeconds: number | null;
  onDragStart: (e: React.PointerEvent, trackIndex: number, original: AudioLoopClipDescriptor, mode: DragMode) => void;
  // `svgRect` is the wedge rect for curve drags.
  // Null for length handles.
  onFadeDragStart: (
    e: React.PointerEvent,
    trackIndex: number,
    original: AudioLoopClipDescriptor,
    mode: FadeDragMode,
    svgRect: DOMRect | null
  ) => void;
  onContextMenu: (e: React.MouseEvent, trackIndex: number, original: AudioLoopClipDescriptor) => void;
  onRenameStart: (trackIndex: number, original: AudioLoopClipDescriptor) => void;
  onRename: (trackIndex: number, original: AudioLoopClipDescriptor, name: string | null) => void;
}) {
  const label = audioLoopClipName(rendered);
  const widthPx = Math.max(2, rendered.lengthBeats * pxPerBeat);
  const narrow = widthPx < CLIP_LABEL_MIN_PX;
  // Clamped: a drag may hold out-of-range values.
  const fadeInHandlePx = clamp(rendered.fadeInBeats * pxPerBeat, 0, widthPx);
  const fadeOutHandlePx = clamp(rendered.fadeOutBeats * pxPerBeat, 0, widthPx);
  const fadeInPath = fadeWedgePath("in", rendered.lengthBeats, rendered.fadeInBeats, rendered.fadeInCurve);
  const fadeOutPath = fadeWedgePath("out", rendered.lengthBeats, rendered.fadeOutBeats, rendered.fadeOutCurve);
  // Fetched for `rendered`, so front trims redraw live.
  // Deep zoom fetches only near the viewport.
  const clipRef = useRef<HTMLDivElement>(null);
  const span = useVisibleClipSpan(clipRef, widthPx, rendered.startBeat * pxPerBeat);
  const waveform = useClipWaveform(rendered, secondsPerBeat, pxPerBeat, fileDurationSeconds, span);
  const slice = waveform && waveform !== "loading" && waveform !== "error" ? waveform : null;
  const partial = slice !== null && (slice.fromFrac > 0 || slice.toFrac < 1);
  // The envelope follows clip gain.
  const gain = Math.pow(10, rendered.gainDb / 20);
  const stretch = rendered.stretchMode !== 0 ? AUDIO_LOOP_STRETCH_MODES[rendered.stretchMode]?.label : undefined;
  const flags = [rendered.muted && "Muted", rendered.reversed && "Reversed", stretch].filter(Boolean).join(", ");
  return (
    <div
      ref={clipRef}
      data-audio-clip={clipKeyId(clipKey(trackIndex, original))}
      onPointerDown={(e) => {
        const rect = e.currentTarget.getBoundingClientRect();
        const offsetX = e.clientX - rect.left;
        // Narrow clips keep a middle to move.
        const grabPx = Math.min(EDGE_GRAB_PX, rect.width / 4);
        const mode: DragMode = offsetX <= grabPx ? "resize-start" : offsetX >= rect.width - grabPx ? "resize-end" : "move";
        onDragStart(e, trackIndex, original, mode);
      }}
      onContextMenu={(e) => onContextMenu(e, trackIndex, original)}
      onDoubleClick={(e) => {
        e.stopPropagation();
        onRenameStart(trackIndex, original);
      }}
      title={`${label}${rendered.name ? ` (${audioLoopClipName({ samplePath: rendered.samplePath })})` : ""}${
        flags ? `, ${flags}` : ""
      }, ${rendered.lengthBeats.toFixed(2)} beats. Double-click to rename, Shift+click to delete, Alt+click to cut.`}
      className={`arrangement-clip arrangement-clip--audio audio-loop-editor__clip ${rendered.muted ? "arrangement-clip--off" : ""} ${
        isSelected ? "arrangement-clip--selected" : ""
      } ${lifted ? "arrangement-clip--lifted" : ""} ${narrow ? "arrangement-clip--narrow" : ""}`}
      style={{
        left: rendered.startBeat * pxPerBeat,
        width: widthPx,
        ["--arrangement-item-color" as string]: color,
      }}
    >
      {slice && (
        <svg
          className="audio-loop-editor__clip-waveform-svg"
          viewBox={`0 0 ${CLIP_WAVEFORM_VIEWBOX} ${CLIP_WAVEFORM_VIEWBOX}`}
          preserveAspectRatio="none"
          style={partial ? { left: `${slice.fromFrac * 100}%`, width: `${(slice.toFrac - slice.fromFrac) * 100}%` } : undefined}
        >
          {/* Matches the node waveforms. */}
          <line
            x1={0}
            y1={CLIP_WAVEFORM_VIEWBOX / 2}
            x2={CLIP_WAVEFORM_VIEWBOX}
            y2={CLIP_WAVEFORM_VIEWBOX / 2}
            stroke={color}
            strokeOpacity={0.3}
            strokeWidth={1}
            vectorEffect="non-scaling-stroke"
          />
          <path
            d={waveformEnvelopePath(slice.minPeaks, slice.maxPeaks, {
              width: CLIP_WAVEFORM_VIEWBOX,
              height: CLIP_WAVEFORM_VIEWBOX,
              margin: 4,
              gain,
            })}
            fill={color}
            fillOpacity={0.5}
            stroke={color}
            strokeOpacity={0.9}
            strokeWidth={1}
            vectorEffect="non-scaling-stroke"
          />
        </svg>
      )}
      {/* Only drawn wedges take the pointer, bending curves. */}
      {(fadeInPath || fadeOutPath) && (
        <svg
          className="audio-loop-editor__clip-waveform-svg"
          viewBox={`0 0 ${CLIP_WAVEFORM_VIEWBOX} ${CLIP_WAVEFORM_VIEWBOX}`}
          preserveAspectRatio="none"
        >
          {fadeInPath && (
            <path
              d={fadeInPath}
              className="audio-loop-editor__clip-fade-wedge"
              onPointerDown={(e) => {
                const svgRect = (e.currentTarget as SVGPathElement).ownerSVGElement?.getBoundingClientRect() ?? null;
                onFadeDragStart(e, trackIndex, original, "fade-in-curve", svgRect);
              }}
            />
          )}
          {fadeOutPath && (
            <path
              d={fadeOutPath}
              className="audio-loop-editor__clip-fade-wedge"
              onPointerDown={(e) => {
                const svgRect = (e.currentTarget as SVGPathElement).ownerSVGElement?.getBoundingClientRect() ?? null;
                onFadeDragStart(e, trackIndex, original, "fade-out-curve", svgRect);
              }}
            />
          )}
        </svg>
      )}
      {renaming ? (
        <span className="arrangement-clip__name--overlay audio-loop-editor__clip-rename">
          <RenameInput className="field-input arrangement-rename" initial={rendered.name ?? ""} onDone={(value) => onRename(trackIndex, original, value)} />
        </span>
      ) : (
        !narrow && (
          <span className="arrangement-clip__name arrangement-clip__name--overlay">
            {label}
            {flags && <span className="arrangement-clip__mode"> {flags}</span>}
          </span>
        )
      )}
      <div className="arrangement-clip__edge arrangement-clip__edge--start" />
      <div className="arrangement-clip__edge arrangement-clip__edge--end" />
      {/* Fade length handles. beginFadeDrag stops move drags. */}
      <div
        className="audio-loop-editor__fade-handle"
        style={{ left: fadeInHandlePx }}
        title={`Fade in: ${rendered.fadeInBeats.toFixed(2)} beats. Drag to change it`}
        onPointerDown={(e) => onFadeDragStart(e, trackIndex, original, "fade-in", null)}
      />
      <div
        className="audio-loop-editor__fade-handle"
        style={{ right: fadeOutHandlePx }}
        title={`Fade out: ${rendered.fadeOutBeats.toFixed(2)} beats. Drag to change it`}
        onPointerDown={(e) => onFadeDragStart(e, trackIndex, original, "fade-out", null)}
      />
    </div>
  );
});

// Playhead lines and readout, written through refs.
// Never React state. Follows the playhead while playing.
function useEditorPlayhead({
  nodeId,
  loopLengthBeats,
  songMode,
  pxPerBeat,
  scrollContainerRef,
  format,
}: {
  nodeId: number;
  loopLengthBeats: number;
  songMode: boolean;
  pxPerBeat: number;
  scrollContainerRef: React.RefObject<HTMLDivElement | null>;
  format: (beat: number) => string;
}) {
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const headerRef = useRef<HTMLDivElement>(null);
  const laneRef = useRef<HTMLDivElement>(null);
  const positionRef = useRef<HTMLSpanElement>(null);

  const redraw = useLiveFrame(
    songMode
      ? [{ channel: "transport", key: "ppqPosition" }]
      : [
          { channel: "audioLoopPlayback", key: nodeId },
          { channel: "transport", key: "ppqPosition" },
        ],
    () => {
      const beat = playheadBeat(nodeId, songMode, loopLengthBeats, isPlaying);
      const left = beat === null ? -1 : beat * pxPerBeat;
      if (positionRef.current) positionRef.current.textContent = beat === null ? "" : format(beat);
      for (const line of [headerRef.current, laneRef.current]) {
        if (!line) continue;
        line.style.visibility = left < 0 ? "hidden" : "visible";
        if (left >= 0) line.style.transform = `translateX(${LABEL_WIDTH + left}px)`;
      }
      const el = scrollContainerRef.current;
      if (!isPlaying || left < 0 || !el) return;
      const visible = el.clientWidth - LABEL_WIDTH;
      if (left < el.scrollLeft || left > el.scrollLeft + visible - 24) el.scrollLeft = Math.max(0, left - 24);
    }
  );
  // Zoom or loop length move it without ticks.
  useLayoutEffect(() => {
    redraw();
  }, [redraw, loopLengthBeats, pxPerBeat, isPlaying, songMode, format]);

  return { headerRef, laneRef, positionRef };
}

// Playhead position in this editor's beats.
// Null while a looping node publishes none.
function playheadBeat(nodeId: number, songMode: boolean, loopLengthBeats: number, isPlaying: boolean): number | null {
  const ppq = liveStore.get("transport", "ppqPosition") ?? 0;
  if (songMode) return ppq;
  const position = liveStore.get("audioLoopPlayback", nodeId) ?? -1;
  if (position >= 0) return clamp(position, 0, 1) * loopLengthBeats;
  if (isPlaying) return null;
  const wrapped = ppq % loopLengthBeats;
  return wrapped < 0 ? wrapped + loopLengthBeats : wrapped;
}

/**
 * Embedded mode, for Arrangement Audio Loop lanes.
 * The arrangement owns zoom, scroll, snap and playhead.
 */
export interface AudioLoopEmbed {
  pxPerBeat: number;
  gridBeats: number;      // snap step.
  viewBeats: number;      // content width in beats.
  trackHeight: number;    // px.
  labelWidth: number;     // px.
  // A press inside the embed.
  onActivate: () => void;
  // Selection can span embeds and other lanes.
  selectedIds: Set<string>;
  onSelect: (update: (prev: Set<string>) => Set<string>) => void;
  // Group drag offset for selected clips.
  dragDeltaBeats: number;
  // Header inspector preview, drawn until commit.
  previewEdit: ClipEdit | null;
  // True: the selection spans places, arrangement drags.
  beginGroupDrag: (e: React.PointerEvent, clipId: string, startBeat: number) => boolean;
  // True when the arrangement took the action.
  groupAction: (action: "copy" | "delete" | "duplicate", ids: Set<string>) => boolean;
  onOwnCopy: () => void;
}

export function AudioLoopEditorPanel({ nodeId, embed }: { nodeId: number; embed?: AudioLoopEmbed }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const tempo = useGraphStore((s) => s.tempo);
  // 0.5 is 120bpm, until a real tempo loads.
  const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
  const setAudioLoopTracks = useGraphStore((s) => s.setAudioLoopTracks);
  const addAudioLoopTrack = useGraphStore((s) => s.addAudioLoopTrack);
  const removeAudioLoopTrack = useGraphStore((s) => s.removeAudioLoopTrack);

  const tracks = node?.data.audioLoopTracks ?? [];
  // Node's loop length, sent back with every commit.
  const loopLengthBeats = node?.data.audioLoopLengthBeats ?? 16;
  // With a lane, edits are bounded by song limit.
  const inArrangement = useAudioLoopInArrangement(nodeId);
  const songMode = inArrangement || embed !== undefined;
  const boundBeats = songMode ? AUDIO_LOOP_SONG_MAX_BEATS : loopLengthBeats;
  // Meter, tempo map and Snap match the Arrangement.
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  const seekTransport = useGraphStore((s) => s.seekTransport);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const tempoMap = useMemo(() => buildTempoMap(tempo, tempoPointsInEffect(arrangement, liveMode)), [tempo, arrangement, liveMode]);
  const grid = useMemo(() => snapGrid(arrangement), [arrangement]);
  // End flag position while dragged.
  const [draftEnd, setDraftEnd] = useState<number | null>(null);
  const endBeats = draftEnd ?? (songMode ? arrangement.songEnd : loopLengthBeats);
  const viewBeats = embed
    ? embed.viewBeats
    : barCeil(arrangement, Math.max(endBeats, songMode ? audioLoopContentEndBeats(tracks) : 0, 1)) + TAIL_BEATS;
  const rowHeight = embed ? embed.trackHeight : AUDIO_LOOP_TRACK_HEIGHT;
  const labelWidth = embed ? embed.labelWidth : LABEL_WIDTH;
  // Filtered array order is track index order.
  const trackPorts = (node?.data.ports ?? []).filter((p) => p.kind === "audio" && p.direction === "out" && p.id >= 100);
  // Whole-file only, for durations, not drawing.
  const waveforms = useWholeFileWaveforms(tracks);
  // A just-dropped path isn't in `waveforms` yet.
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);

  const gridBeats = embed ? embed.gridBeats : grid.step;
  const [zoom, setZoom] = useState(1);
  const pxPerBeat = embed ? embed.pxPerBeat : BASE_PX_PER_BEAT * zoom;
  // Keyed by origin identity. See ClipDragPreview.
  const [liveDrag, setLiveDrag] = useState<Map<string, ClipDragPreview> | null>(null);
  const [ownSelectedIds, setOwnSelectedIds] = useState<Set<string>>(new Set());
  const selectedIds = embed ? embed.selectedIds : ownSelectedIds;
  // Memoized drag callbacks read current embed props here.
  const embedRef = useRef(embed);
  embedRef.current = embed;
  const setSelectedIds = useCallback((update: Set<string> | ((prev: Set<string>) => Set<string>)) => {
    const current = embedRef.current;
    if (current) current.onSelect(typeof update === "function" ? update : () => update);
    else setOwnSelectedIds(update);
  }, []);
  const [marqueeRect, setMarqueeRect] = useState<{ x: number; y: number; width: number; height: number } | null>(null);
  // Panel-local, auto-clearing refusal messages.
  // The toolbar error would be far from the action.
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const statusTimeoutRef = useRef<number | null>(null);
  const reportStatus = useCallback((message: string) => {
    setStatusMessage(message);
    if (statusTimeoutRef.current !== null) window.clearTimeout(statusTimeoutRef.current);
    statusTimeoutRef.current = window.setTimeout(() => setStatusMessage(null), 4000);
  }, []);
  useEffect(
    () => () => {
      if (statusTimeoutRef.current !== null) window.clearTimeout(statusTimeoutRef.current);
    },
    []
  );
  // A ref: copying draws nothing.
  const clipboardRef = useRef<{ trackIndex: number; clip: AudioLoopClipDescriptor }[]>([]);

  // Menu items are built at click time.
  const [menu, setMenu] = useState<{ x: number; y: number; items: ArrangementMenuItem[] } | null>(null);
  // Inline rename, on a clip or track label.
  const [renaming, setRenaming] = useState<{ type: "clip"; key: ClipKey } | { type: "track"; trackIndex: number } | null>(null);
  // Docked inspector preview. Embedded uses the arrangement's.
  const [ownPreviewEdit, setOwnPreviewEdit] = useState<ClipEdit | null>(null);
  const previewEdit = embed ? embed.previewEdit : ownPreviewEdit;

  const panelRef = useRef<HTMLDivElement>(null);
  const laneRef = useRef<HTMLDivElement>(null);
  const scrollContainerRef = useRef<HTMLDivElement>(null);
  // Removes window listeners if unmounted mid-drag.
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  // Track add/remove renumbers indices, so ids go stale.
  // Clip edits never change the count.
  const trackCountRef = useRef(tracks.length);
  useEffect(() => {
    if (trackCountRef.current === tracks.length) return;
    trackCountRef.current = tracks.length;
    setSelectedIds(new Set());
  }, [tracks.length, setSelectedIds]);

  function renderedClip(clip: AudioLoopClipDescriptor, trackIndex: number): AudioLoopClipDescriptor {
    const id = clipKeyId(clipKey(trackIndex, clip));
    const preview = liveDrag?.get(id);
    // Duplicate previews leave the original in place.
    const dragged = preview && !preview.duplicate ? preview.clip : clip;
    const delta = embed?.dragDeltaBeats ?? 0;
    const result = delta !== 0 && selectedIds.has(id) ? { ...dragged, startBeat: dragged.startBeat + delta } : dragged;
    // Applied so inspector drags redraw live.
    return previewEdit && selectedIds.has(id) ? previewEdit(result, editContext) : result;
  }

  function commitTracks(nextTracks: AudioLoopTrackDescriptor[]) {
    void setAudioLoopTracks(nodeId, nextTracks, loopLengthBeats);
  }

  // Lands clips onto `rest`, overwriting, then commits.
  // False when a track would exceed its clip limit.
  function landAndCommit(rest: AudioLoopTrackDescriptor[], landing: { trackIndex: number; clip: AudioLoopClipDescriptor }[]): boolean {
    const next = landAudioClips(rest, landing, secondsPerBeat);
    if (!next) {
      reportStatus(`Refused: a track holds at most ${MAX_CLIPS_PER_TRACK} clips.`);
      return false;
    }
    commitTracks(next);
    return true;
  }

  // The tracks without the clips `ids` names.
  function tracksWithout(ids: Set<string>): AudioLoopTrackDescriptor[] {
    return tracks.map((t, i) => ({ ...t, clips: t.clips.filter((c) => !ids.has(clipKeyId(clipKey(i, c)))) }));
  }

  function changeLoopLength(beats: number) {
    if (!Number.isFinite(beats) || beats <= 0) return;
    void setAudioLoopTracks(nodeId, tracks, beats);
  }

  // For the inspector and menus.
  const selectedClips = tracks.flatMap((t, trackIndex) =>
    t.clips.filter((c) => selectedIds.has(clipKeyId(clipKey(trackIndex, c))))
  );

  // See audioLoopClipEdits.ts.
  const editContext: ClipEditContext = {
    secondsPerBeat,
    boundBeats,
    fileDuration: (path) => resolvedDuration(waveforms.get(path)),
  };

  // Every per-clip edit goes through here.
  // `ids` may be one unselected, right-clicked clip.
  function applyClipEdit(edit: ClipEdit, ids: Set<string> = selectedIds) {
    if (ids.size === 0) return;
    commitTracks(editClips(tracks, ids, edit, editContext));
  }

  // Track M/S toggles. One click, one undo step.
  function changeTrackMuted(trackIndex: number, muted: boolean) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, muted } : t)));
  }
  function changeTrackSoloed(trackIndex: number, soloed: boolean) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, soloed } : t)));
  }
  // Display only; empty restores the default.
  function renameTrack(trackIndex: number, name: string) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, name: name.trim() } : t)));
  }
  function changeTrackColour(trackIndex: number, colour: string) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, colour } : t)));
  }

  // A value commits, null cancels.
  function finishClipRename(trackIndex: number, clip: AudioLoopClipDescriptor, name: string | null) {
    setRenaming(null);
    if (name !== null && name.trim() !== (clip.name ?? "")) applyClipEdit(clipEdits.name(name), new Set([clipKeyId(clipKey(trackIndex, clip))]));
  }

  // Removes clips but keeps the track and port.
  function clearTrack(trackIndex: number) {
    const t = tracks[trackIndex];
    if (!t || t.clips.length === 0) return;
    const removedIds = new Set(t.clips.map((c) => clipKeyId(clipKey(trackIndex, c))));
    commitTracks(tracks.map((tr, i) => (i === trackIndex ? { ...tr, clips: [] } : tr)));
    setSelectedIds((prev) => {
      if (![...prev].some((id) => removedIds.has(id))) return prev;
      const next = new Set(prev);
      removedIds.forEach((id) => next.delete(id));
      return next;
    });
  }

  // Every clip on every track.
  function selectAllClips() {
    const all = new Set<string>();
    tracks.forEach((t, trackIndex) => t.clips.forEach((c) => all.add(clipKeyId(clipKey(trackIndex, c)))));
    setSelectedIds(all);
  }

  // Cuts happen at the drawn playhead.
  function splitBeat(): number | null {
    return playheadBeat(nodeId, songMode, loopLengthBeats, useGraphStore.getState().isPlaying);
  }

  // Cuts clips the playhead is strictly inside.
  function performSplit(ids: Set<string> = selectedIds) {
    const cutAt = splitBeat();
    if (cutAt === null) return;
    let anySplit = false;
    const nextTracks = tracks.map((t, trackIndex) => ({
      ...t,
      clips: t.clips.flatMap((c) => {
        const pieces = ids.has(clipKeyId(clipKey(trackIndex, c))) ? splitClipAt(c, cutAt, secondsPerBeat) : null;
        if (!pieces) return [c];
        anySplit = true;
        return pieces;
      }),
    }));
    if (!anySplit) return;
    if (nextTracks.some((t) => t.clips.length > MAX_CLIPS_PER_TRACK)) {
      reportStatus(`Split refused: a track holds at most ${MAX_CLIPS_PER_TRACK} clips.`);
      return;
    }
    commitTracks(nextTracks);
  }

  // The Arrangement's Shift+click.
  function splitClipOnClick(trackIndex: number, key: ClipKey, beat: number) {
    const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
    let split = false;
    const nextTracks = tracks.map((t, i) => {
      if (i !== trackIndex) return t;
      return {
        ...t,
        clips: t.clips.flatMap((c) => {
          const pieces = sameClipKey(c, i, key) ? splitClipAt(c, beat, secondsPerBeat) : null;
          if (!pieces) return [c];
          split = true;
          return pieces;
        }),
      };
    });
    if (!split) return;
    if (nextTracks.some((t) => t.clips.length > MAX_CLIPS_PER_TRACK)) {
      reportStatus(`Split refused: a track holds at most ${MAX_CLIPS_PER_TRACK} clips.`);
      return;
    }
    commitTracks(nextTracks);
  }

  function grabPanelFocus() {
    // Focus the panel so handleKeyDown receives keys.
    // Embedded must not scroll-jump on focus.
    panelRef.current?.focus({ preventScroll: embed !== undefined });
  }

  // Strips only deleted ids from the selection.
  function deleteSelected(ids: Set<string> = selectedIds) {
    if (ids.size === 0 || embed?.groupAction("delete", ids)) return;
    commitTracks(tracks.map((t, i) => ({ ...t, clips: t.clips.filter((c) => !ids.has(clipKeyId(clipKey(i, c)))) })));
    setSelectedIds((prev) => {
      if (![...prev].some((id) => ids.has(id))) return prev;
      const next = new Set(prev);
      ids.forEach((id) => next.delete(id));
      return next;
    });
  }

  function nudgeSelected(direction: number, fine: boolean) {
    // Fine nudge steps by the minimum clip length.
    const amount = (fine ? MIN_CLIP_LENGTH_BEATS : gridBeats) * direction;
    const items = clipsForIds(tracks, selectedIds);
    if (items.length === 0) return;
    // One shared delta, or clips stack at the ends.
    const minStart = Math.min(...items.map(({ clip }) => clip.startBeat));
    const maxEnd = Math.max(...items.map(({ clip }) => clip.startBeat + clip.lengthBeats));
    const delta = clamp(amount, -minStart, Math.max(0, boundBeats - maxEnd));
    if (delta === 0) return;
    const nextIds = new Set<string>();
    const landing = items.map(({ trackIndex, clip: c }) => {
      const moved = { ...c, startBeat: c.startBeat + delta };
      nextIds.add(clipKeyId(clipKey(trackIndex, moved)));
      return { trackIndex, clip: moved };
    });
    if (landAndCommit(tracksWithout(selectedIds), landing)) setSelectedIds(nextIds);
  }

  function duplicateSelected(ids: Set<string> = selectedIds) {
    if (ids.size === 0 || embed?.groupAction("duplicate", ids)) return;
    // Right after the block's end, spacing kept.
    const items = clipsForIds(tracks, ids);
    if (items.length === 0) return;
    const minStart = Math.min(...items.map(({ clip }) => clip.startBeat));
    const maxEnd = Math.max(...items.map(({ clip }) => clip.startBeat + clip.lengthBeats));
    const offset = maxEnd - minStart;
    if (maxEnd + offset > boundBeats + 1e-9) {
      reportStatus("Duplicate refused: no room before the end.");
      return;
    }
    const nextIds = new Set<string>();
    const landing = items.map(({ trackIndex, clip: c }) => {
      const dupe = { ...c, startBeat: c.startBeat + offset };
      nextIds.add(clipKeyId(clipKey(trackIndex, dupe)));
      return { trackIndex, clip: dupe };
    });
    if (landAndCommit(tracks, landing)) setSelectedIds(nextIds);
  }

  function copySelected(ids: Set<string> = selectedIds) {
    if (embed?.groupAction("copy", ids)) return;
    const items = clipsForIds(tracks, ids).map(({ trackIndex, clip }) => ({ trackIndex, clip: { ...clip } }));
    if (items.length === 0) return;
    clipboardRef.current = items;
    embed?.onOwnCopy();
  }

  function cutClips(ids: Set<string> = selectedIds) {
    if (ids.size === 0) return;
    copySelected(ids);
    deleteSelected(ids);
  }

  // Earliest clip lands at the playhead, same tracks.
  function pasteClipboard() {
    const items = clipboardRef.current;
    const at = splitBeat();
    if (items.length === 0 || at === null) return;
    const offset = at - Math.min(...items.map(({ clip }) => clip.startBeat));
    const nextIds = new Set<string>();
    const landing = items
      .filter(({ trackIndex }) => trackIndex < tracks.length)
      .map(({ trackIndex, clip }) => {
        const maxStart = Math.max(0, boundBeats - clip.lengthBeats);
        const pasted = { ...clip, startBeat: clamp(clip.startBeat + offset, 0, maxStart) };
        nextIds.add(clipKeyId(clipKey(trackIndex, pasted)));
        return { trackIndex, clip: pasted };
      });
    if (landing.length > 0 && landAndCommit(tracks, landing)) setSelectedIds(nextIds);
  }

  function handleKeyDown(e: React.KeyboardEvent<HTMLDivElement>) {
    if (isTextEntry(e.target)) return; // fields keep normal keys

    if (e.key === "Delete" || e.key === "Backspace") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      deleteSelected();
    } else if (e.key === "ArrowLeft" || e.key === "ArrowRight") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      nudgeSelected(e.key === "ArrowLeft" ? -1 : 1, e.shiftKey);
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "d") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      duplicateSelected();
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "c") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      copySelected();
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "x") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      cutClips();
    } else if (e.key === "Escape") {
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      setSelectedIds(new Set());
    } else if (e.key === "F2" || ((e.ctrlKey || e.metaKey) && !e.shiftKey && e.key.toLowerCase() === "r")) {
      // Like double-click rename.
      const only = selectedIds.size === 1 ? clipsForIds(tracks, selectedIds)[0] : undefined;
      if (!only) return;
      e.preventDefault();
      e.stopPropagation();
      setRenaming({ type: "clip", key: clipKey(only.trackIndex, only.clip) });
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "v") {
      if (clipboardRef.current.length === 0) return;
      e.preventDefault();
      e.stopPropagation();
      pasteClipboard();
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "a") {
      // Always taken, or Canvas.tsx selects every node.
      e.preventDefault();
      e.stopPropagation();
      selectAllClips();
    } else if (e.key.toLowerCase() === "s" && !e.ctrlKey && !e.metaKey && !e.altKey) {
      // Split at the playhead.
      if (selectedIds.size === 0) return;
      e.preventDefault();
      e.stopPropagation();
      performSplit();
    }
  }

  async function handleDrop(e: React.DragEvent, trackIndex: number) {
    e.preventDefault();
    const path = e.dataTransfer.getData(DRAG_SAMPLE_PATH_MIME_TYPE);
    if (!path) return;

    // DataTransfer is only valid before any `await`.
    const rect = e.currentTarget.getBoundingClientRect();
    const rawBeat = (e.clientX - rect.left) / pxPerBeat;
    const snapped = e.altKey ? rawBeat : Math.round(rawBeat / gridBeats) * gridBeats;
    const maxStart = Math.max(0, boundBeats - MIN_CLIP_LENGTH_BEATS);
    const startBeat = clamp(snapped, 0, maxStart);

    // Dropped clips default to full sample length.
    // New paths aren't in `waveforms`, so fetch.
    const cachedWf = waveforms.get(path);
    let durationSeconds: number | null = null;
    if (cachedWf && cachedWf !== "loading" && cachedWf !== "error") {
      durationSeconds = cachedWf.durationSeconds;
    } else {
      const wf = await getSampleWaveformWindow(path, 0, 0, 16);
      if (wf.ok) durationSeconds = wf.durationSeconds;
    }
    const fullLengthBeats =
      durationSeconds !== null ? Math.max(MIN_CLIP_LENGTH_BEATS, durationSeconds / secondsPerBeat) : DEFAULT_NEW_CLIP_LENGTH_BEATS;
    const lengthBeats = Math.min(fullLengthBeats, boundBeats - startBeat);

    const newClip: AudioLoopClipDescriptor = {
      samplePath: path,
      startBeat,
      lengthBeats,
      sourceOffsetSeconds: 0,
      stretchMode: 0,
      stretchBpm: 0,
      reversed: false,
      pitchSemitones: 0,
      gainDb: 0,
      fadeInBeats: 0,
      fadeInCurve: 0,
      fadeOutBeats: 0,
      fadeOutCurve: 0,
      muted: false,
    };
    landAndCommit(tracks, [{ trackIndex, clip: newClip }]);
  }

  const beginClipDrag = useCallback(
    (e: React.PointerEvent, trackIndex: number, clip: AudioLoopClipDescriptor, mode: DragMode) => {
      // Right-click only opens the menu.
      if (e.button !== 0) return;
      e.stopPropagation();
      e.preventDefault();
      // Embedded, the arrangement takes Ctrl first.
      if (isToggleClick(e)) {
        const id = clipKeyId(clipKey(trackIndex, clip));
        beginMarqueeSelect(e, () =>
          setSelectedIds((prev) => {
            const next = new Set(prev);
            if (next.has(id)) next.delete(id);
            else next.add(id);
            return next;
          })
        );
        return;
      }
      const startClientX = e.clientX;
      // Move needs Y too: lane changes without X motion.
      const startClientY = e.clientY;
      const original: AudioLoopClipDescriptor = { ...clip };
      const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
      // Resize bounds must use the clip's stretch rate.
      const stretchSpb = effectiveStretchSecondsPerBeat(original, secondsPerBeat);
      let moved = false;
      // Captured once; the panel won't move mid-drag.
      const laneRect = laneRef.current?.getBoundingClientRect() ?? null;
      const key: ClipKey = clipKey(trackIndex, original);

      // Body cursor keeps its shape off the element.
      document.body.style.cursor = mode === "move" ? "grabbing" : "ew-resize";

      function trackIndexFromClientY(clientY: number): number {
        if (!laneRect) return trackIndex;
        const row = Math.floor((clientY - laneRect.top) / rowHeight);
        return clamp(row, 0, Math.max(0, tracks.length - 1));
      }

      // Alt ignores the grid.
      function snapBeats(beats: number, altKey: boolean): number {
        return altKey ? beats : Math.round(beats / gridBeats) * gridBeats;
      }

      function cleanupCommon() {
        document.body.style.cursor = "";
        dragCleanupRef.current = null;
      }

      if (mode === "move") {
        // Multi-clip move. Alt means free, not duplicate.

        // Shift+click deletes at press, whole selection if in.
        if (e.shiftKey) {
          const pressedId = clipKeyId(key);
          deleteSelected(selectedIds.has(pressedId) ? selectedIds : new Set([pressedId]));
          cleanupCommon();
          return;
        }

        // Resolve selection synchronously: the drag set needs it.
        // Grabbing a selected clip keeps the multi-selection.
        const id = clipKeyId(key);
        if (!e.altKey && embedRef.current?.beginGroupDrag(e, id, original.startBeat)) {
          cleanupCommon();
          return;
        }
        let dragSelectedIds: Set<string>;
        if (selectedIds.has(id)) {
          dragSelectedIds = selectedIds; // drag the whole selection
        } else {
          dragSelectedIds = new Set([id]);
          setSelectedIds(dragSelectedIds);
        }

        const dragMembers = clipsForIds(tracks, dragSelectedIds).map(({ trackIndex: mTrack, clip: mClip }) => ({
          trackIndex: mTrack,
          original: mClip,
          key: clipKey(mTrack, mClip),
        }));

        // Clamp once for the whole set.
        // Per-member clamping would collapse relative offsets.
        // Math.max guards an inverted range.
        const boundStart = Math.min(...dragMembers.map((m) => m.original.startBeat));
        const boundEnd = Math.max(...dragMembers.map((m) => m.original.startBeat + m.original.lengthBeats));
        const minTrackBound = Math.min(...dragMembers.map((m) => m.trackIndex));
        const maxTrackBound = Math.max(...dragMembers.map((m) => m.trackIndex));

        // Initial preview equals the originals.
        let previews = new Map<string, ClipDragPreview>(
          dragMembers.map((m) => [
            clipKeyId(m.key),
            { key: m.key, clip: m.original, mode, trackIndex: m.trackIndex, duplicate: false },
          ])
        );

        function recomputeMove(clientX: number, clientY: number, altKey: boolean) {
          const dxBeats = (clientX - startClientX) / pxPerBeat;
          const candidateTrackIndex = trackIndexFromClientY(clientY);

          // Snap the grabbed clip; others shift equally.
          const rawDeltaBeats = snapBeats(original.startBeat + dxBeats, altKey) - original.startBeat;
          const minDelta = -boundStart;
          const maxDelta = Math.max(minDelta, boundBeats - boundEnd);
          const deltaBeats = clamp(rawDeltaBeats, minDelta, maxDelta);

          const rawDeltaTrack = candidateTrackIndex - trackIndex;
          const deltaTrack = clamp(rawDeltaTrack, -minTrackBound, tracks.length - 1 - maxTrackBound);

          previews = new Map(
            dragMembers.map((m) => [
              clipKeyId(m.key),
              {
                key: m.key,
                clip: { ...m.original, startBeat: m.original.startBeat + deltaBeats },
                mode,
                trackIndex: m.trackIndex + deltaTrack,
                duplicate: false,
              },
            ])
          );
        }

        setLiveDrag(previews);

        function onMove(ev: PointerEvent) {
          if (Math.abs(ev.clientX - startClientX) > 2 || Math.abs(ev.clientY - startClientY) > 2) moved = true;
          recomputeMove(ev.clientX, ev.clientY, ev.altKey);
          setLiveDrag(previews);
        }

        function cleanup() {
          window.removeEventListener("pointermove", onMove);
          window.removeEventListener("pointerup", onUp);
          cleanupCommon();
        }

        function onUp() {
          cleanup();
          setLiveDrag(null);
          if (!moved) {
            // Click only. Alt+click cuts at the pointer.
            if (e.altKey && laneRect) {
              const raw = (startClientX - laneRect.left) / pxPerBeat;
              splitClipOnClick(trackIndex, key, Math.round(raw / gridBeats) * gridBeats);
            }
            return;
          }

          const finalMembers = dragMembers.map((m) => {
            const p = previews.get(clipKeyId(m.key))!; // every member has a preview
            return { originTrackIndex: m.trackIndex, originKey: m.key, destTrackIndex: p.trackIndex, clip: p.clip };
          });

          // Drops overwrite; originals are lifted first.
          const landing = finalMembers.map((m) => ({ trackIndex: m.destTrackIndex, clip: m.clip }));
          const rest = tracks.map((t, i) => ({
            ...t,
            clips: t.clips.filter((c) => !finalMembers.some((m) => m.originTrackIndex === i && sameClipKey(c, i, m.originKey))),
          }));
          if (!landAndCommit(rest, landing)) return;
          // Re-key selected members that moved.
          setSelectedIds((prev) => {
            let next = prev;
            for (const m of finalMembers) {
              const oldId = clipKeyId(m.originKey);
              const newId = clipKeyId(clipKey(m.destTrackIndex, m.clip));
              if (newId !== oldId && next.has(oldId)) {
                if (next === prev) next = new Set(prev);
                next.delete(oldId);
                next.add(newId);
              }
            }
            return next;
          });
        }

        window.addEventListener("pointermove", onMove);
        window.addEventListener("pointerup", onUp);
        dragCleanupRef.current = cleanup;
        return;
      }

      // Resize trims only the grabbed clip.
      let preview: AudioLoopClipDescriptor = original;
      setSelectedIds(new Set([clipKeyId(key)]));

      function recompute(clientX: number, altKey: boolean) {
        const dxBeats = (clientX - startClientX) / pxPerBeat;
        if (mode === "resize-end") {
          const maxLengthTimeline = Math.max(MIN_CLIP_LENGTH_BEATS, boundBeats - original.startBeat);
          // Also cap by the source audio remaining.
          // Without a duration, bound by timeline only.
          const wf = waveforms.get(original.samplePath);
          const resolvedWf = wf && wf !== "loading" && wf !== "error" ? wf : null;
          const maxLengthSource = resolvedWf
            ? Math.max(MIN_CLIP_LENGTH_BEATS, (resolvedWf.durationSeconds - original.sourceOffsetSeconds) / stretchSpb)
            : Infinity;
          const maxLength = Math.min(maxLengthTimeline, maxLengthSource);
          const newLength = clamp(snapBeats(original.lengthBeats + dxBeats, altKey), MIN_CLIP_LENGTH_BEATS, maxLength);
          preview = { ...original, lengthBeats: newLength };
        } else {
          const end = original.startBeat + original.lengthBeats;
          // Front trim cannot pass the source start.
          const minStartFromSource = original.startBeat - original.sourceOffsetSeconds / stretchSpb;
          const minStart = Math.max(0, minStartFromSource);
          const newStart = clamp(snapBeats(original.startBeat + dxBeats, altKey), minStart, end - MIN_CLIP_LENGTH_BEATS);
          const deltaBeats = newStart - original.startBeat;
          // Must use minStartFromSource's rate to reach 0.
          const newSourceOffset = Math.max(0, original.sourceOffsetSeconds + deltaBeats * stretchSpb);
          preview = { ...original, startBeat: newStart, lengthBeats: end - newStart, sourceOffsetSeconds: newSourceOffset };
        }
      }

      setLiveDrag(new Map([[clipKeyId(key), { key, clip: preview, mode, trackIndex, duplicate: false }]]));

      function onMove(ev: PointerEvent) {
        if (Math.abs(ev.clientX - startClientX) > 2) moved = true;
        recompute(ev.clientX, ev.altKey);
        setLiveDrag(new Map([[clipKeyId(key), { key, clip: preview, mode, trackIndex, duplicate: false }]]));
      }

      function cleanup() {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        cleanupCommon();
      }

      function onUp() {
        cleanup();
        setLiveDrag(null);
        if (!moved) return; // just a click
        // Overwrites what it now covers.
        if (!landAndCommit(tracksWithout(new Set([clipKeyId(key)])), [{ trackIndex, clip: preview }])) return;
        // A front trim changes identity, so re-key.
        const newId = clipKeyId(clipKey(trackIndex, preview));
        const oldId = clipKeyId(key);
        if (newId !== oldId) {
          setSelectedIds((prev) => {
            if (!prev.has(oldId)) return prev;
            const next = new Set(prev);
            next.delete(oldId);
            next.add(newId);
            return next;
          });
        }
      }

      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      dragCleanupRef.current = cleanup;
    },
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [tracks, loopLengthBeats, boundBeats, rowHeight, gridBeats, tempo, nodeId, pxPerBeat, waveforms, selectedIds, secondsPerBeat]
  );

  // Fade handles and wedge drags, one clip only.
  // Reuses `liveDrag`, so readers stay mode-agnostic.
  const beginFadeDrag = useCallback(
    (e: React.PointerEvent, trackIndex: number, clip: AudioLoopClipDescriptor, mode: FadeDragMode, svgRect: DOMRect | null) => {
      // Right-click must bubble to the clip's menu.
      if (e.button !== 0) return;
      e.stopPropagation();
      e.preventDefault();
      const startClientX = e.clientX;
      const startClientY = e.clientY;
      const original: AudioLoopClipDescriptor = { ...clip };
      const key: ClipKey = clipKey(trackIndex, original);
      let moved = false;
      let preview: AudioLoopClipDescriptor = original;

      document.body.style.cursor = mode === "fade-in" || mode === "fade-out" ? "ew-resize" : "ns-resize";

      // Grabbing a handle also selects the clip.
      if (isToggleClick(e)) {
        setSelectedIds((prev) => {
          const next = new Set(prev);
          const id = clipKeyId(key);
          if (next.has(id)) next.delete(id);
          else next.add(id);
          return next;
        });
      } else {
        setSelectedIds(new Set([clipKeyId(key)]));
      }

      // Curve drags fix `t` at pointerdown; Y bends.
      // Seed from the curve value, avoiding a jump.
      let curveT = 0.5;
      if ((mode === "fade-in-curve" || mode === "fade-out-curve") && svgRect && svgRect.width > 0) {
        const wholeClipFraction = clamp((startClientX - svgRect.left) / svgRect.width, 0, 1);
        const localBeats = wholeClipFraction * original.lengthBeats;
        curveT =
          mode === "fade-in-curve"
            ? clamp(localBeats / Math.max(1e-6, original.fadeInBeats), 0, 1)
            : clamp((localBeats - (original.lengthBeats - original.fadeOutBeats)) / Math.max(1e-6, original.fadeOutBeats), 0, 1);
      }
      const curveBaseValue =
        mode === "fade-in-curve"
          ? fadeGainAt(curveT, 0, 1, original.fadeInCurve)
          : mode === "fade-out-curve"
            ? fadeGainAt(curveT, 1, 0, original.fadeOutCurve)
            : 0;

      function recompute(clientX: number, clientY: number) {
        if (mode === "fade-in") {
          const dxBeats = (clientX - startClientX) / pxPerBeat;
          // Clamping keeps the two fades from crossing.
          preview = { ...original, fadeInBeats: clampFadeIn(original, original.fadeInBeats + dxBeats) };
        } else if (mode === "fade-out") {
          const dxBeats = (clientX - startClientX) / pxPerBeat; // dragging the right handle left grows it
          preview = { ...original, fadeOutBeats: clampFadeOut(original, original.fadeOutBeats - dxBeats) };
        } else {
          const deltaY = startClientY - clientY; // up increases, as in Knob.tsx
          const targetValue = clamp(curveBaseValue + deltaY / FADE_CURVE_DRAG_RANGE_PX, 0, 1);
          const y0 = mode === "fade-in-curve" ? 0 : 1;
          const y1 = mode === "fade-in-curve" ? 1 : 0;
          // The [-1, 1] clamp only keeps drags sane.
          const newCurve = clamp(solveTensionForValue(curveT, y0, y1, targetValue), -1, 1);
          preview = mode === "fade-in-curve" ? { ...original, fadeInCurve: newCurve } : { ...original, fadeOutCurve: newCurve };
        }
      }

      // One-entry Map, matching what readers expect.
      setLiveDrag(new Map([[clipKeyId(key), { key, clip: preview, mode, trackIndex, duplicate: false }]]));

      function onMove(ev: PointerEvent) {
        if (Math.abs(ev.clientX - startClientX) > 2 || Math.abs(ev.clientY - startClientY) > 2) moved = true;
        recompute(ev.clientX, ev.clientY);
        setLiveDrag(new Map([[clipKeyId(key), { key, clip: preview, mode, trackIndex, duplicate: false }]]));
      }

      function cleanup() {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        document.body.style.cursor = "";
        dragCleanupRef.current = null;
      }

      function onUp() {
        cleanup();
        setLiveDrag(null);
        if (!moved) return; // just a click
        commitTracks(
          tracks.map((t, i) =>
            i === trackIndex ? { ...t, clips: t.clips.map((c) => (sameClipKey(c, trackIndex, key) ? preview : c)) } : t
          )
        );
      }

      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      dragCleanupRef.current = cleanup;
    },
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [tracks, loopLengthBeats, nodeId, pxPerBeat]
  );

  // Embedded, the arrangement takes Ctrl first.
  function isToggleClick(e: React.PointerEvent): boolean {
    return e.ctrlKey || e.metaKey;
  }

  // Zone select. Plain replaces, Ctrl adds.
  // A click without drag runs `onClick`, else clears.
  const beginMarqueeSelect = useCallback(
    (e: React.PointerEvent, onClick?: () => void) => {
      if (e.button !== 0) return;
      const containerRect = laneRef.current?.getBoundingClientRect();
      if (!containerRect) return;
      const startX = e.clientX - containerRect.left;
      const startY = e.clientY - containerRect.top;
      const additive = e.ctrlKey || e.metaKey;
      let rect = { x: startX, y: startY, width: 0, height: 0 };

      beginGesture(
        e,
        (_dx, _dy, ev) => {
          const x = ev.clientX - containerRect.left;
          const y = ev.clientY - containerRect.top;
          rect = { x: Math.min(startX, x), y: Math.min(startY, y), width: Math.abs(x - startX), height: Math.abs(y - startY) };
          setMarqueeRect(rect);
        },
        (dragged) => {
          setMarqueeRect(null);
          if (!dragged) {
            if (onClick) onClick();
            else if (!additive) setSelectedIds(new Set());
            return;
          }
          const hits = new Set<string>();
          tracks.forEach((t, trackIndex) => {
            const top = trackIndex * rowHeight;
            const bottom = top + rowHeight;
            if (bottom < rect.y || top > rect.y + rect.height) return;
            t.clips.forEach((c) => {
              const left = c.startBeat * pxPerBeat;
              const right = left + c.lengthBeats * pxPerBeat;
              if (right < rect.x || left > rect.x + rect.width) return;
              hits.add(clipKeyId(clipKey(trackIndex, c)));
            });
          });
          setSelectedIds((prev) => (additive ? new Set([...prev, ...hits]) : hits));
        }
      );
    },
    [tracks, pxPerBeat, rowHeight, setSelectedIds]
  );

  // --- ruler: click to move the playhead, drag the End flag ---
  function beatAtClientX(clientX: number): number {
    const el = scrollContainerRef.current;
    if (!el) return 0;
    return Math.max(0, (clientX - el.getBoundingClientRect().left + el.scrollLeft - LABEL_WIDTH) / pxPerBeat);
  }

  function onRulerPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    const beat = grid.snap(beatAtClientX(e.clientX));
    const end = songMode ? arrangement.songEnd : loopLengthBeats;
    void seekTransport(end > 0 ? Math.min(end, beat) : beat);
  }

  // Song end in song mode, else loop length.
  function onEndPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    e.stopPropagation();
    let next = endBeats;
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        next = Math.max(grid.step, grid.snap(beatAtClientX(ev.clientX)));
        setDraftEnd(next);
      },
      (dragged) => {
        setDraftEnd(null);
        if (!dragged) return;
        if (songMode) void commitArrangement(setSongEnd(arrangement, next));
        else changeLoopLength(next);
      }
    );
  }

  function zoomBy(factor: number) {
    setZoom((z) => clamp(z * factor, ZOOM_MIN, ZOOM_MAX));
  }

  // Ctrl+wheel zoom anchored under the cursor.
  // The new pxPerBeat exists only after re-render.
  // So stash the anchor and fix scrollLeft then.
  const zoomAnchorRef = useRef<{ beat: number; cursorX: number } | null>(null);
  useEffect(() => {
    const anchor = zoomAnchorRef.current;
    const el = scrollContainerRef.current;
    if (!anchor || !el) return;
    zoomAnchorRef.current = null;
    el.scrollLeft = anchor.beat * pxPerBeat + LABEL_WIDTH - anchor.cursorX;
  }, [pxPerBeat]);

  // Native non-passive listener, not JSX onWheel.
  // React's wheel listener is passive, ignoring preventDefault.
  // WebView2 would then zoom the whole page.
  function handleWheelZoom(e: WheelEvent) {
    const el = scrollContainerRef.current;
    if (!el) return;
    // Chromium may already turn Shift+wheel into deltaX.
    if (e.shiftKey && !e.ctrlKey) {
      e.preventDefault();
      el.scrollLeft += e.deltaX !== 0 ? e.deltaX : e.deltaY;
      return;
    }
    if (!e.ctrlKey) return; // plain wheel scrolls natively
    e.preventDefault();
    const cursorX = e.clientX - el.getBoundingClientRect().left;
    zoomAnchorRef.current = { beat: (el.scrollLeft + cursorX - LABEL_WIDTH) / pxPerBeat, cursorX };
    zoomBy(e.deltaY < 0 ? ZOOM_STEP : 1 / ZOOM_STEP);
  }

  useEffect(() => {
    const el = scrollContainerRef.current;
    if (!el) return;
    el.addEventListener("wheel", handleWheelZoom, { passive: false });
    return () => el.removeEventListener("wheel", handleWheelZoom);
  }, [pxPerBeat]);

  const laneWidth = viewBeats * pxPerBeat;
  const laneHeight = tracks.length * rowHeight;

  // A selected clip's menu acts on the selection.
  // stopPropagation blocks the lane's empty-space menu.
  function openMenu(e: React.MouseEvent, items: ArrangementMenuItem[]) {
    e.preventDefault();
    e.stopPropagation();
    setMenu({ x: e.clientX, y: e.clientY, items });
  }

  // Picks commit; "Default" clears.
  function colourItems(current: string | null, anySet: boolean, apply: (hex: string) => void, defaultLabel: string): ArrangementMenuItem[] {
    return [
      { label: "Color", separatorBefore: true, colorPicker: { current, onPick: apply } },
      { label: defaultLabel, disabled: !anySet, onSelect: () => apply("") },
    ];
  }

  function handleClipContextMenu(e: React.MouseEvent, trackIndex: number, clip: AudioLoopClipDescriptor) {
    const key = clipKey(trackIndex, clip);
    const targets = effectiveClipTargets(tracks, selectedIds, { trackIndex, key });
    const ids = new Set(targets.map((t) => clipKeyId(clipKey(t.trackIndex, t.clip))));
    const targetClips = targets.map((t) => t.clip);
    const allMuted = targetClips.length > 0 && targetClips.every((c) => c.muted);
    const allReversed = targetClips.length > 0 && targetClips.every((c) => c.reversed);
    const stretch = commonValue(targetClips, (c) => c.stretchMode);
    const sharedColour = commonValue(targetClips, (c) => c.colour ?? "");
    const atBeat = splitBeat();
    const splittable = atBeat !== null && targetClips.some((c) => atBeat > c.startBeat && atBeat < c.startBeat + c.lengthBeats);
    openMenu(e, [
      {
        label: "Split at playhead",
        detail: atBeat === null ? "S" : `S, bar ${barNumberAt(arrangement, atBeat).toFixed(2)}`,
        disabled: !splittable,
        onSelect: () => performSplit(ids),
      },
      { label: "Rename", detail: "Ctrl+R", separatorBefore: true, onSelect: () => setRenaming({ type: "clip", key }) },
      ...colourItems(sharedColour || null, targetClips.some((c) => c.colour), (hex) => applyClipEdit(clipEdits.colour(hex), ids), "Track Color"),
      { label: allMuted ? "Unmute" : "Mute", separatorBefore: true, onSelect: () => applyClipEdit(clipEdits.muted(!allMuted), ids) },
      { label: allReversed ? "Play Forward" : "Reverse", onSelect: () => applyClipEdit(clipEdits.reversed(!allReversed), ids) },
      {
        label: "Stretch",
        children: AUDIO_LOOP_STRETCH_MODES.map((opt) => ({
          label: opt.label,
          checked: stretch === opt.value,
          onSelect: () => applyClipEdit(clipEdits.stretchMode(opt.value), ids),
        })),
      },
      { label: "Remove Fades", onSelect: () => applyClipEdit(clipEdits.removeFades(), ids) },
      { label: "Reset Gain", onSelect: () => applyClipEdit(clipEdits.gain(0), ids) },
      { label: "Copy", detail: "Ctrl+C", separatorBefore: true, onSelect: () => copySelected(ids) },
      { label: "Cut", detail: "Ctrl+X", onSelect: () => cutClips(ids) },
      { label: "Paste at playhead", detail: "Ctrl+V", disabled: clipboardRef.current.length === 0, onSelect: () => pasteClipboard() },
      { label: "Duplicate", detail: "Ctrl+D", onSelect: () => duplicateSelected(ids) },
      { label: "Delete", detail: "Del", danger: true, separatorBefore: true, onSelect: () => deleteSelected(ids) },
    ]);
  }

  function handleTrackContextMenu(e: React.MouseEvent, i: number) {
    const track = tracks[i];
    if (!track) return;
    openMenu(e, [
      { label: "Rename", onSelect: () => setRenaming({ type: "track", trackIndex: i }) },
      ...colourItems(track.colour || null, !!track.colour, (hex) => changeTrackColour(i, hex), "Default Color"),
      { label: track.muted ? "Unmute" : "Mute", separatorBefore: true, onSelect: () => changeTrackMuted(i, !track.muted) },
      { label: track.soloed ? "Unsolo" : "Solo", onSelect: () => changeTrackSoloed(i, !track.soloed) },
      { label: "Clear Track", disabled: track.clips.length === 0, onSelect: () => clearTrack(i) },
      { label: "Add Track", separatorBefore: true, onSelect: () => void addAudioLoopTrack(nodeId) },
      {
        label: "Remove Track",
        danger: true,
        disabled: tracks.length <= 1,
        onSelect: () => trackPorts[i] && void removeAudioLoopTrack(nodeId, trackPorts[i].id),
      },
    ]);
  }

  // Lane only, not a clip inside.
  function handleLaneContextMenu(e: React.MouseEvent<HTMLDivElement>) {
    if (e.target !== e.currentTarget) return;
    openMenu(e, [
      { label: "Paste at playhead", detail: "Ctrl+V", disabled: clipboardRef.current.length === 0, onSelect: () => pasteClipboard() },
      { label: "Select All", detail: "Ctrl+A", onSelect: selectAllClips },
      { label: "Add Track", separatorBefore: true, onSelect: () => void addAudioLoopTrack(nodeId) },
    ]);
  }

  function isRenamingClip(trackIndex: number, clip: AudioLoopClipDescriptor): boolean {
    return renaming?.type === "clip" && sameClipKey(clip, trackIndex, renaming.key);
  }
  const startClipRename = useCallback((trackIndex: number, clip: AudioLoopClipDescriptor) => {
    setRenaming({ type: "clip", key: clipKey(trackIndex, clip) });
  }, []);

  // Embedded, these playhead refs stay unattached.
  const formatAt = useCallback((beat: number) => formatPosition(beat, arrangement, tempoMap), [arrangement, tempoMap]);
  const playhead = useEditorPlayhead({ nodeId, loopLengthBeats, songMode, pxPerBeat, scrollContainerRef, format: formatAt });

  // Being moved or trimmed right now?
  function isLifted(trackIndex: number, clip: AudioLoopClipDescriptor): boolean {
    const id = clipKeyId(clipKey(trackIndex, clip));
    if ((embed?.dragDeltaBeats ?? 0) !== 0 && selectedIds.has(id)) return true;
    const preview = liveDrag?.get(id);
    return preview !== undefined && !preview.duplicate && (preview.mode === "move" || preview.mode.startsWith("resize"));
  }

  // Labels and lanes, shared by dock and embed.
  const body = (
    <>
        <div className="audio-loop-editor__body-row">
          <div className="audio-loop-editor__track-labels">
            {tracks.map((track, i) => (
              <div
                key={i}
                onContextMenu={(e) => handleTrackContextMenu(e, i)}
                onDoubleClick={() => setRenaming({ type: "track", trackIndex: i })}
                className={`arrangement-lane__label audio-loop-editor__track-label-row ${
                  track.muted ? "audio-loop-editor__track-label-row--muted" : ""
                }`}
                style={{ height: rowHeight, width: labelWidth, ["--arrangement-lane-color" as string]: audioLoopTrackColour(track, i) }}
                title={`${audioLoopTrackName(track, i)}: double-click to rename, right-click for its color, Clear and Remove`}
              >
                <span className="arrangement-lane__name">
                  {renaming?.type === "track" && renaming.trackIndex === i ? (
                    <RenameInput
                      className="field-input arrangement-rename"
                      initial={track.name ?? ""}
                      onDone={(value) => {
                        setRenaming(null);
                        if (value !== null && value.trim() !== (track.name ?? "")) renameTrack(i, value);
                      }}
                    />
                  ) : (
                    audioLoopTrackName(track, i)
                  )}
                </span>
                {/* Raw flags; the backend resolves audibility. */}
                <button
                  type="button"
                  title={track.muted ? "Unmute track" : "Mute track: silences its mixdown and its own Audio Out port"}
                  onClick={() => changeTrackMuted(i, !track.muted)}
                  onDoubleClick={(e) => e.stopPropagation()}
                  className={chipButtonClass(track.muted ? "danger" : "neutral", "audio-loop-editor__track-chip")}
                >
                  M
                </button>
                <button
                  type="button"
                  title={track.soloed ? "Unsolo track" : "Solo track: mutes every other track's mixdown and port"}
                  onClick={() => changeTrackSoloed(i, !track.soloed)}
                  onDoubleClick={(e) => e.stopPropagation()}
                  className={chipButtonClass(track.soloed ? "warn" : "neutral", "audio-loop-editor__track-chip")}
                >
                  S
                </button>
              </div>
            ))}
          </div>

          <div ref={laneRef} className="audio-loop-editor__lane-area" style={{ width: laneWidth, height: laneHeight }}>
            {tracks.map((track, trackIndex) => (
              <div
                key={trackIndex}
                onDragOver={(e) => e.preventDefault()}
                onDrop={(e) => handleDrop(e, trackIndex)}
                onPointerDown={(e) => beginMarqueeSelect(e)}
                onContextMenu={handleLaneContextMenu}
                className="audio-loop-editor__track-lane"
                style={{ height: rowHeight, width: laneWidth }}
                title="Drop a sample to place a clip. Drag to select a zone. Clips overwrite what they land on."
              >
                {track.clips.map((clip, clipIndex) => {
                  // The ghost overlay draws cross-track and duplicate clips.
                  const originId = clipKeyId(clipKey(trackIndex, clip));
                  const preview = liveDrag?.get(originId);
                  if (preview && preview.mode === "move" && !preview.duplicate && preview.trackIndex !== preview.key.trackIndex) {
                    return null;
                  }
                  return (
                    <ClipBody
                      key={`${clip.samplePath}:${clip.startBeat}:${clipIndex}`}
                      original={clip}
                      rendered={renderedClip(clip, trackIndex)}
                      trackIndex={trackIndex}
                      color={audioLoopClipColour(clip, track, trackIndex)}
                      isSelected={selectedIds.has(originId)}
                      lifted={isLifted(trackIndex, clip)}
                      renaming={isRenamingClip(trackIndex, clip)}
                      pxPerBeat={pxPerBeat}
                      secondsPerBeat={secondsPerBeat}
                      fileDurationSeconds={resolvedDuration(waveforms.get(clip.samplePath))}
                      onDragStart={beginClipDrag}
                      onFadeDragStart={beginFadeDrag}
                      onContextMenu={handleClipContextMenu}
                      onRenameStart={startClipRename}
                      onRename={finishClipRename}
                    />
                  );
                })}
              </div>
            ))}
            {/* Ghosts: duplicates and clips crossing tracks. */}
            {liveDrag &&
              Array.from(liveDrag.values())
                .filter((p) => p.mode === "move" && (p.duplicate || p.trackIndex !== p.key.trackIndex))
                .map((p) => (
                  <div
                    key={clipKeyId(p.key)}
                    className="audio-loop-editor__ghost-overlay"
                    style={{ top: p.trackIndex * rowHeight, height: rowHeight, width: laneWidth }}
                  >
                    <ClipBody
                      original={p.clip}
                      rendered={p.clip}
                      trackIndex={p.trackIndex}
                      color={audioLoopClipColour(p.clip, tracks[p.trackIndex], p.trackIndex)}
                      isSelected
                      lifted
                      renaming={false}
                      pxPerBeat={pxPerBeat}
                      secondsPerBeat={secondsPerBeat}
                      fileDurationSeconds={resolvedDuration(waveforms.get(p.clip.samplePath))}
                      onDragStart={() => {}}
                      onFadeDragStart={() => {}}
                      onContextMenu={() => {}}
                      onRenameStart={() => {}}
                      onRename={() => {}}
                    />
                  </div>
                ))}
            {marqueeRect && (
              <div
                className="arrangement-timeline__marquee"
                style={{ left: marqueeRect.x, top: marqueeRect.y, width: marqueeRect.width, height: marqueeRect.height }}
              />
            )}
          </div>
        </div>
      {menu && <ArrangementMenu x={menu.x} y={menu.y} items={menu.items} onClose={() => setMenu(null)} />}
    </>
  );

  const status = statusMessage && (
    <p className="audio-loop-editor__status-message" role="status">
      {statusMessage}
    </p>
  );

  if (embed) {
    return (
      <div
        ref={panelRef}
        tabIndex={-1}
        data-audio-loop-node={nodeId}
        onPointerDownCapture={() => {
          grabPanelFocus();
          embed.onActivate();
        }}
        onKeyDown={handleKeyDown}
        className="audio-loop-editor audio-loop-editor--embed"
        style={{ width: labelWidth + laneWidth }}
      >
        {status}
        {body}
      </div>
    );
  }

  // Docked: header tools, ruler, time grid.
  const endLabel = songMode ? "Song end" : "Loop end";
  const endBars = barNumberAt(arrangement, endBeats) - 1;
  return (
    <div
      ref={panelRef}
      tabIndex={-1}
      onPointerDownCapture={grabPanelFocus}
      onKeyDown={handleKeyDown}
      className="audio-loop-editor"
    >
      <DockHeader
        meta={
          <>
            <span ref={playhead.positionRef} className="arrangement-panel__position" title="Playhead: bar.beat and minutes:seconds" />
            <span title={`${endLabel}: drag the End flag on the ruler`}>
              {songMode
                ? endBeats > 0
                  ? `Song timeline, ends at bar ${endBars + 1}`
                  : "Song timeline"
                : `Loop, ${endBars} ${endBars === 1 ? "bar" : "bars"}, ${formatClock(tempoMap.secondsAt(endBeats))}`}
            </span>
          </>
        }
        tools={
          <>
            {selectedClips.length > 0 && (
              <div className="arrangement-panel__inspector">
                <AudioLoopClipInspector clips={selectedClips} onEdit={(edit) => applyClipEdit(edit)} onPreview={(edit) => setOwnPreviewEdit(() => edit)} variant="header" />
              </div>
            )}
            {inArrangement && (
              <span
                className={chipButtonClass("selected", "audio-loop-editor__song-badge")}
                title="This Audio Loop is in the arrangement: its clips play once on the song timeline"
              >
                Arrangement
              </span>
            )}
            <button
              type="button"
              className={chipButtonClass("action")}
              onClick={() => void addAudioLoopTrack(nodeId)}
              title="Add a track to this Audio Loop"
            >
              + Track
            </button>
            <DockSeparator />
            <DockFieldLabel>Snap</DockFieldLabel>
            <Select
              className="arrangement-panel__snap"
              options={SNAP_OPTIONS}
              value={arrangement.snap}
              onChange={(v) => void commitArrangement(setSnap(arrangement, v))}
            />
          </>
        }
      />
      {status}

      <div className="arrangement-panel__body">
        <div ref={scrollContainerRef} className="arrangement-timeline">
          <div className="arrangement-timeline__inner" style={{ width: LABEL_WIDTH + laneWidth }}>
            <TimeGrid meter={arrangement} pxPerBeat={pxPerBeat} contentBeats={viewBeats} left={LABEL_WIDTH} />

            <div className="arrangement-timeline__header">
              <div className="arrangement-timeline__row arrangement-timeline__row--ruler">
                <div className="arrangement-timeline__label arrangement-timeline__label--blank" />
                <div
                  className="arrangement-ruler"
                  onPointerDown={onRulerPointerDown}
                  title="Click to move the playhead. Drag the End flag to set the end."
                >
                  <RulerTicks meter={arrangement} tempoMap={tempoMap} pxPerBeat={pxPerBeat} contentBeats={viewBeats} />
                  {endBeats > 0 && (
                    <div
                      className="arrangement-ruler__song-end"
                      style={{ left: endBeats * pxPerBeat }}
                      onPointerDown={onEndPointerDown}
                      title={`${endLabel}, bar ${barNumberAt(arrangement, endBeats)} (${formatClock(tempoMap.secondsAt(endBeats))}): drag to move`}
                    >
                      <span className="arrangement-ruler__song-end-flag">End</span>
                    </div>
                  )}
                </div>
              </div>
              <div ref={playhead.headerRef} className="arrangement-timeline__playhead audio-loop-editor__playhead" />
            </div>

            {body}

            {tracks.length === 0 && (
              <div className="arrangement-timeline__row arrangement-lane arrangement-lane--empty">
                <div className="arrangement-timeline__label arrangement-timeline__label--blank" />
                <span className="arrangement-timeline__hint">No tracks. Add one with + Track.</span>
              </div>
            )}
            {/* Keeps the label column opaque below tracks. */}
            <div className="arrangement-timeline__row arrangement-timeline__row--fill">
              <div className="arrangement-timeline__label arrangement-timeline__label--blank arrangement-timeline__label--fill" />
            </div>

            {/* Past the end nothing plays. */}
            {endBeats > 0 && (
              <div className="arrangement-timeline__after-end" style={{ top: RULER_ROW_PX, left: LABEL_WIDTH + endBeats * pxPerBeat }} />
            )}
            <div ref={playhead.laneRef} className="arrangement-timeline__playhead audio-loop-editor__playhead" />
          </div>
        </div>
      </div>
    </div>
  );
}
