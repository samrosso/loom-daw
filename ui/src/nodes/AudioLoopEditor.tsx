/**
 * AudioLoopEditor: an Audio Loop's tracks, edited the way the Arrangement
 * panel edits its lanes. Docked (the node's "Edit" button, EditorPanel.tsx)
 * it is a small Arrangement of its own: the same header bar, ruler (bars
 * and minutes:seconds, click to move the playhead, an End flag for the
 * loop length or the song end), time grid, Snap, lane labels and clips.
 * Embedded (AudioLoopLane.tsx) only the track rows render, on the
 * Arrangement's own geometry, and the Arrangement owns the selection.
 *
 * Gestures match the Arrangement, and the app-wide modifier convention
 * (Ctrl adds, Shift removes, Alt frees): drag a clip to move it (onto
 * another track too), drag an edge to trim it, Shift+click deletes,
 * Alt+click cuts, Ctrl+click toggles, Ctrl+drag selects a zone. A track
 * has no clip to draw, so a plain drag on its empty space also selects a
 * zone. Clips overwrite what they land on (landAudioClips), like switch
 * clips. Keys: Delete, Ctrl+C/X/V (paste at the playhead), Ctrl+D, Ctrl+A,
 * F2 or Ctrl+R, Escape, arrows nudge by the snap (Shift finer), S splits the
 * selection at the playhead. Alt while dragging or dropping ignores the grid.
 *
 * A clip has no id: its identity is (trackIndex, startBeat, samplePath),
 * ClipKey, re-keyed after every commit that moves it. Trimming the front
 * edge pulls sourceOffsetSeconds forward at the clip's own stretch rate,
 * the inverse of AudioLoopProcessor::renderWindow's beats-to-seconds math.
 * Every edit goes through setAudioLoopTracks, one commit and one undo step;
 * a drag previews locally in `liveDrag` and commits on release.
 */
import { memo, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { DRAG_SAMPLE_PATH_MIME_TYPE } from "@/Palette";
import { clamp } from "@/nodes/pianoRollShared";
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
// The Arrangement panel's own pieces, so both views look and behave alike.
import { ArrangementMenu, type ArrangementMenuItem } from "@/arrangement/ArrangementMenu";
import { RenameInput } from "@/arrangement/RenameInput";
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

const BASE_PX_PER_BEAT = 28;
const LABEL_WIDTH = 150;   // .arrangement-timeline__label
const RULER_ROW_PX = 30;   // .arrangement-timeline__row--ruler
const TAIL_BEATS = 16;     // empty room after the content, so the End flag stays grabbable
const EDGE_GRAB_PX = 5;    // .arrangement-clip__edge
const CLIP_LABEL_MIN_PX = 24;   // narrower, a clip drops its label, as in the Arrangement
const DEFAULT_NEW_CLIP_LENGTH_BEATS = 4.0; // matches AudioLoopClipDescriptor::lengthBeats's own C++ default
const CLIP_WAVEFORM_VIEWBOX = 100; // arbitrary — preserveAspectRatio="none" stretches it to the clip's real size
// Vertical pixels for a fade's full 0..1 gain sweep while dragging its
// curve, the same as a knob's full sweep (lib/knob/Knob.tsx).
const FADE_CURVE_DRAG_RANGE_PX = 150;

const ZOOM_MIN = 0.25;
const ZOOM_MAX = 32; // 3200%, about the Arrangement's own deepest zoom
const ZOOM_STEP = 1.25;

// "fade-in"/"fade-out" are the corner-handle horizontal drag (sets
// fadeInBeats/fadeOutBeats); "fade-in-curve"/"fade-out-curve" are the fade
// wedge's own vertical drag (bends fadeInCurve/fadeOutCurve) — see
// beginFadeDrag's own comment. All four reuse the exact same `liveDrag`
// preview state move/resize already use (AudioLoop editor Tier 1 §4.4/§6
// step 4), so ClipBody's mode-agnostic renderedClip()/sameClipKey() lookup
// needs no changes to pick them up.
type DragMode = "move" | "resize-start" | "resize-end" | "fade-in" | "fade-out" | "fade-in-curve" | "fade-out-curve";
type FadeDragMode = Extract<DragMode, "fade-in" | "fade-out" | "fade-in-curve" | "fade-out-curve">;

// A clip's identity for the duration of one drag/lookup/selection entry —
// captured once at drag start (never updated as the live preview moves),
// same "identity by original content, not by array index" convention
// PianoRollEditor.tsx's own NoteKey establishes, since AudioLoopClipDescriptor
// has no id field of its own either.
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

// AudioLoop editor Tier 1 §4.8/§4.9/§6 step 6 — one live-drag preview entry.
// `key` is the ORIGIN identity (captured once at drag start, matching
// ClipKey's own "never updated mid-drag" contract) — `liveDrag` is keyed by
// `clipKeyId(key)`, so every reader looks a clip up by where it STARTED, not
// where its preview currently is. `trackIndex` is this preview's own
// candidate/destination track (only ever different from `key.trackIndex`
// for a "move" preview that has crossed lanes). `duplicate` is true only for
// an Alt-drag "move" preview (§4.9): when true, `renderedClip()` below must
// NOT substitute this preview in place of the real clip at its origin — the
// real clip stays fully visible and unchanged there, and the ghost-overlay
// block is what actually draws the moving copy instead. False for every
// other drag mode (plain move, resize, fade), which DO substitute in place,
// exactly as every one of them already did before this step.
type ClipDragPreview = { key: ClipKey; clip: AudioLoopClipDescriptor; mode: DragMode; trackIndex: number; duplicate: boolean };

// Pulls a resolved file's whole-file duration out of the panel's
// `waveforms` map (useWholeFileWaveforms), or null while it's still
// loading/unresolved/errored — the one thing ClipBody's own per-clip fetch
// (useClipWaveform) needs from that coarser map, to mirror a reversed
// clip's sourceOffsetSeconds into a forward-time window (see that hook's
// own comment).
function resolvedDuration(wf: WaveformState | undefined): number | null {
  return wf && wf !== "loading" && wf !== "error" ? wf.durationSeconds : null;
}

function isTypingInField(target: EventTarget | null): boolean {
  return target instanceof HTMLInputElement || target instanceof HTMLSelectElement || target instanceof HTMLTextAreaElement;
}

// Mirrors Source/Nodes/AudioLoopProcessor.cpp's fadeShape() (AudioLoop
// editor Tier 1 §2.2) exactly — the SAME fixed-midpoint quadratic Bezier
// curveLfoShared.ts's own evaluateCurve already uses for CurveLfoPoint's
// `curve` field, just parameterized by a literal y0/y1 pair instead of a
// whole CurveLfoPoint array (there's no shared C++/TS schema either way —
// AGENTS.md gotcha #8 — so this is its own small mirror, not a call into
// curveLfoShared). Deliberately UNCLAMPED, like evaluateCurve itself: only
// the real audio-thread fadeShape() clamps its output to [0,1] for the
// actual render (Source/Nodes/AudioLoopProcessor.cpp's own comment explains
// why — a large |curve| can push the raw Bezier outside [0,1]). This copy
// is only ever used to read "what value does the curve currently pass
// through at this t," to seed a drag — the same role evaluateCurve plays in
// CurveLfoEditor.tsx's own beginSegmentDrag.
function fadeGainAt(t: number, y0: number, y1: number, curve: number): number {
  const control = (y0 + y1) / 2 + curve;
  const oneMinusT = 1 - t;
  return oneMinusT * oneMinusT * y0 + 2 * t * oneMinusT * control + t * t * y1;
}

// Builds the filled fade-wedge SVG path for one edge of a clip, in the SAME
// 0..CLIP_WAVEFORM_VIEWBOX square ClipBody's waveform <svg> already uses
// (preserveAspectRatio="none" stretches both to the clip's real on-screen
// box identically, so they always line up with no separate real-pixel
// measurement needed). `y` here is DISPLAY space, not gain: 0 = top = full
// gain, CLIP_WAVEFORM_VIEWBOX = bottom = silence — the inverse of gain
// itself, so the shaded wedge reads as "how much level this region is
// losing," the same convention every DAW's own fade-triangle overlay uses.
// A real `Q` command traces the exact fixed-midpoint Bezier fadeGainAt
// (and the backend's own fadeShape) evaluates — same "an SVG Q command
// traces it exactly" precedent curveLfoShared.ts's own curvePathD sets, not
// a dense-sampled polyline. `edge === "in"`/`"out"` are mirror images of
// each other (the fade's own control-point midpoint is fixed to the fade's
// OWN x-span, never the whole clip's), not two independently-tuned shapes.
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
    // Bottom-left (t=0, gain=0, display bottom) curving up to the top edge
    // at fadeX (t=1, gain=1, display top), closed back down along the fade's
    // own right edge — the classic fade-in wedge: shaded below the curve,
    // clear above it.
    return `M0,${CLIP_WAVEFORM_VIEWBOX} Q${controlX.toFixed(2)},${controlY.toFixed(2)} ${fadeX.toFixed(2)},0 L${fadeX.toFixed(2)},${CLIP_WAVEFORM_VIEWBOX} Z`;
  }
  const startX = CLIP_WAVEFORM_VIEWBOX - fadeX;
  const controlX = startX + fadeX / 2;
  // Mirror of the fade-in case: top-left of the fade-out zone (t=0, gain=1)
  // curving down to the bottom-right corner (t=1, gain=0, the clip's own
  // end), closed back along the bottom.
  return `M${startX.toFixed(2)},0 Q${controlX.toFixed(2)},${controlY.toFixed(2)} ${CLIP_WAVEFORM_VIEWBOX},${CLIP_WAVEFORM_VIEWBOX} L${startX.toFixed(2)},${CLIP_WAVEFORM_VIEWBOX} Z`;
}

// Splits one clip at beat `x` (AudioLoop editor Tier 1 §4.2): A keeps the
// fade-in and loses the fade-out, B the reverse; everything else carries
// over. B is a front-trimmed copy, so its sourceOffsetSeconds pulls forward
// at the clip's own stretch rate, as a front-edge trim does. Reversed clips
// need no special case: the offset is measured against the buffer the
// audio thread plays. Null when a half would be shorter than
// MIN_CLIP_LENGTH_BEATS, a silent refusal.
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

// Resolves a selection-id set back into concrete {trackIndex, clip} pairs —
// shared by every clip-menu action (§4.10) AND the multi-clip drag set
// (§4.8), both of which need the SAME "which clips does this id set
// actually refer to, right now" lookup. A plain module-level function
// (tracks/ids passed explicitly, no component closure) rather than another
// inline `tracks.forEach(...)` per call site — copySelected below used to
// hand-roll exactly this loop for itself alone; it now just calls this.
function clipsForIds(tracks: AudioLoopTrackDescriptor[], ids: Set<string>): { trackIndex: number; clip: AudioLoopClipDescriptor }[] {
  const result: { trackIndex: number; clip: AudioLoopClipDescriptor }[] = [];
  tracks.forEach((t, trackIndex) => {
    t.clips.forEach((c) => {
      if (ids.has(clipKeyId(clipKey(trackIndex, c)))) result.push({ trackIndex, clip: c });
    });
  });
  return result;
}

// AudioLoop editor Tier 1 §4.10's own "standard node-editor convention" —
// same one Canvas.tsx's NodeMenuContent already established for a
// right-clicked NODE (see that component's own selectedIds prop comment):
// if the clip a context menu was opened on is part of the CURRENT selection,
// every menu action acts on the whole selection; otherwise it acts on just
// that one clip, leaving the actual selection state untouched either way
// (computed fresh here, at render time, never by calling setSelectedIds as
// a side effect of the right-click itself — see this file's own header
// comment for why that matters). Looks the clip up fresh in `tracks` rather
// than trusting a captured descriptor.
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

// One clip, drawn as an Arrangement clip (.arrangement-clip): tinted body
// and border in its colour (audioLoopClipColour: its own, else its
// track's), the name over the content as on an automation clip, a muted
// clip hatched like an Off switch clip. The waveform and the fade wedges
// fill the body. `rendered` is the clip as drawn (a drag's preview, an
// inspector preview), `original` its identity.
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
  // Being dragged: floats over the others, as .arrangement-clip--lifted.
  lifted: boolean;
  // Inline rename open on this clip; onRename(null) cancels it.
  renaming: boolean;
  pxPerBeat: number;
  secondsPerBeat: number;
  fileDurationSeconds: number | null;
  onDragStart: (e: React.PointerEvent, trackIndex: number, original: AudioLoopClipDescriptor, mode: DragMode) => void;
  // A fade handle or wedge. `svgRect` is the wedge <svg>'s rect, which the
  // curve drags need to find where along the fade they grabbed; null for
  // the length handles.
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
  // Kept inside the box even while a drag holds an out-of-range value.
  const fadeInHandlePx = clamp(rendered.fadeInBeats * pxPerBeat, 0, widthPx);
  const fadeOutHandlePx = clamp(rendered.fadeOutBeats * pxPerBeat, 0, widthPx);
  const fadeInPath = fadeWedgePath("in", rendered.lengthBeats, rendered.fadeInBeats, rendered.fadeInCurve);
  const fadeOutPath = fadeWedgePath("out", rendered.lengthBeats, rendered.fadeOutBeats, rendered.fadeOutCurve);
  // Fetched for `rendered`, so a live front trim redraws the right window.
  // A long clip at deep zoom fetches only the part near the viewport.
  const clipRef = useRef<HTMLDivElement>(null);
  const span = useVisibleClipSpan(clipRef, widthPx, rendered.startBeat * pxPerBeat);
  const waveform = useClipWaveform(rendered, secondsPerBeat, pxPerBeat, fileDurationSeconds, span);
  const slice = waveform && waveform !== "loading" && waveform !== "error" ? waveform : null;
  const partial = slice !== null && (slice.fromFrac > 0 || slice.toFrac < 1);
  // The envelope follows the clip's gain.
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
        // Scaled like .arrangement-clip__edge: a narrow clip keeps a middle to move.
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
          {/* Centre line and stroke weight match the node waveforms. */}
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
      {/* Fade wedges over the waveform. The <svg> ignores the pointer, only
          a drawn wedge takes it: grabbing a wedge bends its curve. */}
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
          <RenameInput initial={rendered.name ?? ""} onDone={(value) => onRename(trackIndex, original, value)} />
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
      {/* Fade length handles: corner nubs, above the edges where they meet
          (z-index in nodes.css). beginFadeDrag stops the press so it never
          starts a move. */}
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

// The playhead, two lines moved once per frame through refs, never through
// React state: one over the ruler, one over the tracks, the Arrangement's
// own pair, plus the header's bar.beat and m:ss readout (`format`). Also
// keeps the playhead in view while playing.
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
  // Zoom or loop length move the line without a position tick.
  useLayoutEffect(() => {
    redraw();
  }, [redraw, loopLengthBeats, pxPerBeat, isPlaying, songMode, format]);

  return { headerRef, laneRef, positionRef };
}

// Where the playhead stands, in this editor's beats. Song mode follows the
// transport; a looping node its own loop position, or the transport
// wrapped into the loop while stopped. Null while a looping node plays
// without publishing a position (a MIDI trigger it is waiting for).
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
 * Arrangement panel (Audio Loop lanes): the editor's track rows embedded in
 * the arrangement timeline, with every clip gesture of the docked editor.
 * The arrangement owns zoom, scroll, snap, the ruler and the playhead, so
 * the embedded editor renders only its track labels and lanes, sized to
 * the arrangement's own geometry. See ArrangementTimeline.tsx.
 */
export interface AudioLoopEmbed {
  pxPerBeat: number;
  gridBeats: number;      // the arrangement's snap step
  viewBeats: number;      // the arrangement's content width, in beats
  trackHeight: number;    // one track row, px
  labelWidth: number;     // the arrangement's label column, px
  // A press inside the embed.
  onActivate: () => void;
  // The arrangement owns the selection, so it can span this embed, other
  // embeds and the switch and automation lanes (arrangement/groupSelection.ts).
  selectedIds: Set<string>;
  onSelect: (update: (prev: Set<string>) => Set<string>) => void;
  // A group drag in progress: the selected clips draw this far away.
  dragDeltaBeats: number;
  // A knob drag on the Arrangement header's clip inspector: the selected
  // clips draw with this edit applied until it commits.
  previewEdit: ClipEdit | null;
  // A plain press on clip `clipId`. True when the selection spans several
  // places: the arrangement then runs the drag, and this editor stays out.
  beginGroupDrag: (e: React.PointerEvent, clipId: string, startBeat: number) => boolean;
  // Same for an action on `ids`. True when the arrangement took it.
  groupAction: (action: "copy" | "delete" | "duplicate", ids: Set<string>) => boolean;
  onOwnCopy: () => void;
}

export function AudioLoopEditorPanel({ nodeId, embed }: { nodeId: number; embed?: AudioLoopEmbed }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const tempo = useGraphStore((s) => s.tempo);
  // Beats-to-seconds for the current tempo — same fallback beginClipDrag's
  // own local copy uses (0.5 == 120bpm) for the brief window before a real
  // tempo has loaded. Kept at panel scope (rather than only inside
  // beginClipDrag) since ClipBody's waveform slice needs it too, for every
  // clip, not just the one being dragged.
  const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
  const setAudioLoopTracks = useGraphStore((s) => s.setAudioLoopTracks);
  const addAudioLoopTrack = useGraphStore((s) => s.addAudioLoopTrack);
  const removeAudioLoopTrack = useGraphStore((s) => s.removeAudioLoopTrack);

  const tracks = node?.data.audioLoopTracks ?? [];
  // The node's own loop length: what every commit sends back, and the
  // timeline while the node loops.
  const loopLengthBeats = node?.data.audioLoopLengthBeats ?? 16;
  // Arrangement mode: the node has an Audio Loop lane, so its clips sit on
  // the song timeline. Edits are then bounded by the song limit, not the
  // loop length, and the view spans the song.
  const inArrangement = useAudioLoopInArrangement(nodeId);
  const songMode = inArrangement || embed !== undefined;
  const boundBeats = songMode ? AUDIO_LOOP_SONG_MAX_BEATS : loopLengthBeats;
  // The Arrangement's meter, tempo map and Snap: the docked editor reads
  // time exactly as the panel does.
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  const seekTransport = useGraphStore((s) => s.seekTransport);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const tempoMap = useMemo(() => buildTempoMap(tempo, tempoPointsInEffect(arrangement, liveMode)), [tempo, arrangement, liveMode]);
  const grid = useMemo(() => snapGrid(arrangement), [arrangement]);
  // The End flag while it is dragged: the song end, or the loop length.
  const [draftEnd, setDraftEnd] = useState<number | null>(null);
  const endBeats = draftEnd ?? (songMode ? arrangement.songEnd : loopLengthBeats);
  const viewBeats = embed
    ? embed.viewBeats
    : barCeil(arrangement, Math.max(endBeats, songMode ? audioLoopContentEndBeats(tracks) : 0, 1)) + TAIL_BEATS;
  const rowHeight = embed ? embed.trackHeight : AUDIO_LOOP_TRACK_HEIGHT;
  const labelWidth = embed ? embed.labelWidth : LABEL_WIDTH;
  // Array order == track identity (see AudioLoopTrackDescriptor's own
  // comment) — the same order this filtered list already reflects, so
  // trackPorts[i].id is exactly track i's own live port id, with no need to
  // re-derive the "100 + index" id scheme client-side.
  const trackPorts = (node?.data.ports ?? []).filter((p) => p.kind === "audio" && p.direction === "out" && p.id >= 100);
  // Coarse, whole-file only — the per-clip drawn waveform now comes from
  // ClipBody's own useClipWaveform instead (see that hook's own comment).
  // This map still backs everything that only needs a file's total
  // duration: a freshly dropped clip's default length (handleDrop below),
  // a resize handle's source-length bound, and changeReversed's mirrored
  // offset — none of which need per-clip resolution.
  const waveforms = useWholeFileWaveforms(tracks);
  // Direct fetch for handleDrop below — a just-dropped path isn't in
  // `waveforms` yet (that map only starts fetching once a clip already
  // references the path), so capping the new clip's length needs its own
  // round trip rather than reading the not-yet-resolved cache.
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);

  const gridBeats = embed ? embed.gridBeats : grid.step;
  const [zoom, setZoom] = useState(1);
  const pxPerBeat = embed ? embed.pxPerBeat : BASE_PX_PER_BEAT * zoom;
  // A Map, not a single entry, since AudioLoop editor Tier 1 §4.8 made a
  // "move" drag able to preview more than one clip at once — see
  // ClipDragPreview's own comment for what each entry means and why it's
  // keyed by ORIGIN identity. Every reader below (renderedClip, the
  // per-track clip-hide check, the ghost overlay) looks a clip up by its own
  // key rather than comparing against one shared drag state.
  const [liveDrag, setLiveDrag] = useState<Map<string, ClipDragPreview> | null>(null);
  const [ownSelectedIds, setOwnSelectedIds] = useState<Set<string>>(new Set());
  const selectedIds = embed ? embed.selectedIds : ownSelectedIds;
  // A ref so the drag callbacks below, memoized on their own deps, always
  // reach the current embed props.
  const embedRef = useRef(embed);
  embedRef.current = embed;
  const setSelectedIds = useCallback((update: Set<string> | ((prev: Set<string>) => Set<string>)) => {
    const current = embedRef.current;
    if (current) current.onSelect(typeof update === "function" ? update : () => update);
    else setOwnSelectedIds(update);
  }, []);
  const [marqueeRect, setMarqueeRect] = useState<{ x: number; y: number; width: number; height: number } | null>(null);
  // Transient in-panel refusal/status messages (AudioLoop editor Tier 1
  // §4.2's capacity-guard "report") — this panel had no existing
  // panel-local status surface to reuse, and the app-wide lastError/
  // app-toolbar__error mechanism (see store.ts's own "Could not add
  // another track (32 is the maximum)" precedent for addAudioLoopTrack's
  // own capacity guard) renders in the OUTER app toolbar, not inside this
  // docked panel, so it doesn't satisfy "report" the way a refusal
  // surfaced right where the user is already looking does. A local
  // string, auto-clearing on a short timer, is the smallest thing that
  // fits — same transient-message shape, scoped to this panel instead of
  // the whole app.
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
  // Ctrl+C's clips for Ctrl+V. A ref: copying draws nothing.
  const clipboardRef = useRef<{ trackIndex: number; clip: AudioLoopClipDescriptor }[]>([]);

  // The open right-click menu (AudioLoop editor Tier 1 §4.10), drawn with
  // the Arrangement panel's own ArrangementMenu so both views share one
  // look. Its items are built at the click from the live tracks.
  const [menu, setMenu] = useState<{ x: number; y: number; items: ArrangementMenuItem[] } | null>(null);
  // The inline rename field: on one clip, or on one track's label.
  const [renaming, setRenaming] = useState<{ type: "clip"; key: ClipKey } | { type: "track"; trackIndex: number } | null>(null);
  // The docked inspector's knob drag preview. Embedded, the arrangement's.
  const [ownPreviewEdit, setOwnPreviewEdit] = useState<ClipEdit | null>(null);
  const previewEdit = embed ? embed.previewEdit : ownPreviewEdit;

  const panelRef = useRef<HTMLDivElement>(null);
  const laneRef = useRef<HTMLDivElement>(null);
  const scrollContainerRef = useRef<HTMLDivElement>(null);
  // Lets an unmount mid-drag (panel closed, or switched to a different node
  // — EditorPanel.tsx keys this component by node id) tear down the
  // still-live window listeners instead of leaking them — same precedent
  // PianoRollEditor.tsx's own dragCleanupRef establishes. Shared by the clip
  // and fade drags, only one of which runs at a time.
  const dragCleanupRef = useRef<(() => void) | null>(null);
  useEffect(() => () => dragCleanupRef.current?.(), []);

  // A track add/remove can renumber every surviving track's own index (see
  // store.ts's removeAudioLoopTrack comment) — selection ids embed
  // trackIndex, so they'd silently point at the wrong track otherwise. Clip
  // edits (move/delete/duplicate/nudge) never change track *count*, only a
  // track's own clips, so this never fires mid-edit and clobber the
  // selection those operations already set themselves.
  const trackCountRef = useRef(tracks.length);
  useEffect(() => {
    if (trackCountRef.current === tracks.length) return;
    trackCountRef.current = tracks.length;
    setSelectedIds(new Set());
  }, [tracks.length, setSelectedIds]);

  function renderedClip(clip: AudioLoopClipDescriptor, trackIndex: number): AudioLoopClipDescriptor {
    const id = clipKeyId(clipKey(trackIndex, clip));
    const preview = liveDrag?.get(id);
    // A duplicate-mode preview (§4.9) never substitutes in place — see
    // ClipDragPreview's own `duplicate` field comment. The original renders
    // unchanged here; the moving copy is drawn separately below instead.
    const dragged = preview && !preview.duplicate ? preview.clip : clip;
    const delta = embed?.dragDeltaBeats ?? 0;
    const result = delta !== 0 && selectedIds.has(id) ? { ...dragged, startBeat: dragged.startBeat + delta } : dragged;
    // An inspector knob drag (gain, fade curves) only commits on release:
    // applying its edit here is what makes the clip redraw live meanwhile.
    return previewEdit && selectedIds.has(id) ? previewEdit(result, editContext) : result;
  }

  function commitTracks(nextTracks: AudioLoopTrackDescriptor[]) {
    void setAudioLoopTracks(nodeId, nextTracks, loopLengthBeats);
  }

  // Drops `landing` onto `rest` (the tracks without them) and commits:
  // each clip overwrites what lies under it, as on a switch lane. False,
  // with a message, when a track would pass its clip limit.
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

  // The selected clips, for the inspector and the menus.
  const selectedClips = tracks.flatMap((t, trackIndex) =>
    t.clips.filter((c) => selectedIds.has(clipKeyId(clipKey(trackIndex, c))))
  );

  // What a clip edit needs beyond the clip (audioLoopClipEdits.ts): the
  // tempo, how far a clip may reach, and each file's duration.
  const editContext: ClipEditContext = {
    secondsPerBeat,
    boundBeats,
    fileDuration: (path) => resolvedDuration(waveforms.get(path)),
  };

  // Every per-clip edit (gain, fades, curves, stretch, reverse, mute, name,
  // colour) goes through here: the inspector, the clip menu and the
  // keyboard share audioLoopClipEdits.ts with the Arrangement header's
  // inspector. One commit, one undo step. `ids` defaults to the selection;
  // the clip menu passes the right-clicked clip alone when it is outside it.
  function applyClipEdit(edit: ClipEdit, ids: Set<string> = selectedIds) {
    if (ids.size === 0) return;
    commitTracks(editClips(tracks, ids, edit, editContext));
  }

  // Track header M/S toggles (AudioLoop editor Tier 1 §4.7) — a single
  // track's own muted/soloed flag, committed through the exact same
  // setAudioLoopTracks path every other edit in this panel already uses, so
  // both are undo-tracked with no new bridge call. No local/optimistic
  // knob-style state needed (unlike the gain knob above): a click is one
  // discrete toggle, not a drag gesture, same "no local state" precedent
  // MixerNode.tsx's own MixerMuteButton already sets for a plain click-
  // toggle chip button.
  function changeTrackMuted(trackIndex: number, muted: boolean) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, muted } : t)));
  }
  function changeTrackSoloed(trackIndex: number, soloed: boolean) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, soloed } : t)));
  }
  // Names and colours are display only; empty restores the default.
  function renameTrack(trackIndex: number, name: string) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, name: name.trim() } : t)));
  }
  function changeTrackColour(trackIndex: number, colour: string) {
    commitTracks(tracks.map((t, i) => (i === trackIndex ? { ...t, colour } : t)));
  }

  // The rename field closed on a clip: a value commits, null cancels.
  function finishClipRename(trackIndex: number, clip: AudioLoopClipDescriptor, name: string | null) {
    setRenaming(null);
    if (name !== null && name.trim() !== (clip.name ?? "")) applyClipEdit(clipEdits.name(name), new Set([clipKeyId(clipKey(trackIndex, clip))]));
  }

  // Track-header context menu's own "Clear Track" (AudioLoop editor Tier 1
  // §4.10) — removes every clip on one track, keeping the track itself (and
  // its mute/solo state) intact. Distinct from "Remove Track" (the existing
  // ✕ button/removeAudioLoopTrack), which deletes the track's own port too.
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

  // Ctrl+A (§4.11) and the empty-lane menu's "Select All" (§4.10) both land
  // here — every clip on every track, regardless of which track's lane was
  // actually right-clicked/focused.
  function selectAllClips() {
    const all = new Set<string>();
    tracks.forEach((t, trackIndex) => t.clips.forEach((c) => all.add(clipKeyId(clipKey(trackIndex, c)))));
    setSelectedIds(all);
  }

  // Where S and Split cut: the playhead, as drawn.
  function splitBeat(): number | null {
    return playheadBeat(nodeId, songMode, loopLengthBeats, useGraphStore.getState().isPlaying);
  }

  // S: every clip of `ids` the playhead falls strictly inside is cut there.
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

  // One clip cut at `beat`: the arrangement's Shift+click.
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
    // Any pointerdown inside the panel focuses its own container (capture
    // phase, so it runs before a click on an actual <input>/<select> lets
    // the browser's own default focus behavior take over) — that's what
    // lets handleKeyDown below actually receive Delete/arrow/Ctrl+D/C/V,
    // since none of the clip/lane elements are natively focusable.
    // Embedded, the arrangement scrolls: a press must not jump it.
    panelRef.current?.focus({ preventScroll: embed !== undefined });
  }

  // `ids` defaults to `selectedIds` (AudioLoop editor Tier 1 §6 step 6),
  // same convention as every other function in this section. Unlike the old
  // unconditional `setSelectedIds(new Set())`, this only strips whatever
  // subset of the CURRENT selection was actually part of `ids` — a
  // menu-triggered delete of a single non-selected clip (§4.10's "acts on
  // that clip alone" case) must leave an unrelated existing selection
  // completely untouched, not wipe it wholesale.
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
    // Fine nudge reuses the clip-length floor as its step — the smallest
    // legal increment already defined for this data, rather than inventing
    // a second precision constant.
    const amount = (fine ? MIN_CLIP_LENGTH_BEATS : gridBeats) * direction;
    const nextIds = new Set<string>();
    const landing = clipsForIds(tracks, selectedIds).map(({ trackIndex, clip: c }) => {
      const maxStart = Math.max(0, boundBeats - c.lengthBeats);
      const moved = { ...c, startBeat: clamp(c.startBeat + amount, 0, maxStart) };
      nextIds.add(clipKeyId(clipKey(trackIndex, moved)));
      return { trackIndex, clip: moved };
    });
    if (landAndCommit(tracksWithout(selectedIds), landing)) setSelectedIds(nextIds);
  }

  function duplicateSelected(ids: Set<string> = selectedIds) {
    if (ids.size === 0 || embed?.groupAction("duplicate", ids)) return;
    // Right after the block's own end, spacing kept, as in the Arrangement.
    const items = clipsForIds(tracks, ids);
    if (items.length === 0) return;
    const minStart = Math.min(...items.map(({ clip }) => clip.startBeat));
    const maxEnd = Math.max(...items.map(({ clip }) => clip.startBeat + clip.lengthBeats));
    const offset = maxEnd - minStart;
    const nextIds = new Set<string>();
    const landing = items.map(({ trackIndex, clip: c }) => {
      const maxStart = Math.max(0, boundBeats - c.lengthBeats);
      const dupe = { ...c, startBeat: clamp(c.startBeat + offset, 0, maxStart) };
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

  // Ctrl+V: the earliest copied clip lands at the playhead, as in the
  // Arrangement, each clip back on its own track.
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
    if (isTypingInField(e.target)) return; // let a rename field or the inspector's inputs behave normally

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
      // Renames the one selected clip, as a double-click does.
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
      // Always taken, clips or not: Canvas.tsx's window-level Ctrl+A would
      // otherwise select every node behind this panel.
      e.preventDefault();
      e.stopPropagation();
      selectAllClips();
    } else if (e.key.toLowerCase() === "s" && !e.ctrlKey && !e.metaKey && !e.altKey) {
      // Split the selection at the playhead.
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

    // Everything read off `e` has to happen before any `await` — a
    // DataTransfer is only valid synchronously during the native drop
    // event, so `path`/`rect`/`clientX`/`altKey` are all captured here,
    // before the waveform fetch below.
    const rect = e.currentTarget.getBoundingClientRect();
    const rawBeat = (e.clientX - rect.left) / pxPerBeat;
    const snapped = e.altKey ? rawBeat : Math.round(rawBeat / gridBeats) * gridBeats;
    const maxStart = Math.max(0, boundBeats - MIN_CLIP_LENGTH_BEATS);
    const startBeat = clamp(snapped, 0, maxStart);

    // A dropped clip defaults to the sample's own full length, not an
    // arbitrary fixed size — only the loop's own remaining space can crop
    // it shorter. The `waveforms` map only starts fetching a path once a
    // clip referencing it already exists in `tracks` (useWholeFileWaveforms's
    // own effect), so for a path dropped here for the first time it's never
    // resolved yet at this point — fall through to an explicit whole-file
    // window fetch rather than guessing. DEFAULT_NEW_CLIP_LENGTH_BEATS only
    // still applies when the duration truly can't be known (an unreadable/
    // undecodable file).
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
      // A right-click's pointerdown does nothing here: no selection change,
      // no drag. The contextmenu event that follows opens the clip menu.
      if (e.button !== 0) return;
      e.stopPropagation();
      e.preventDefault();
      // Ctrl: a drag selects a zone, a click toggles this clip. Embedded,
      // the arrangement takes Ctrl before it gets here.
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
      // Only the move branch reads this: a drag that crosses into another
      // lane WITHOUT moving horizontally is a real gesture, but an X-only
      // "did this actually move?" test would score it as a plain click and
      // drop the whole thing on release. Resize stays X-only below — a vertical wobble
      // there genuinely is nothing.
      const startClientY = e.clientY;
      const original: AudioLoopClipDescriptor = { ...clip };
      const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
      // This clip's own source-consumption rate — a stretched clip's cut
      // eats source audio faster/slower than the project's plain
      // secondsPerBeat would suggest, so both resize bounds below (how much
      // source is left to extend into / how far the front trim can reach
      // back) must bound against THIS rate, not the raw project one, or a
      // stretched clip's resize handles either refuse to extend as far as
      // the source can really supply or let the drag go further than it can
      // (see effectiveStretchSecondsPerBeat's own comment). Only the
      // resize branch below actually reads it, but it's cheap and keeping
      // it here (rather than duplicated in that branch) matches how the
      // rest of this shared setup is laid out.
      const stretchSpb = effectiveStretchSecondsPerBeat(original, secondsPerBeat);
      let moved = false;
      // Captured once, like beginMarqueeSelect's own containerRect — cheap,
      // and this panel doesn't resize/scroll itself mid-drag.
      const laneRect = laneRef.current?.getBoundingClientRect() ?? null;
      const key: ClipKey = clipKey(trackIndex, original);

      // Forces the cursor for the whole gesture, not just while hovering
      // the clip itself — without this, dragging a resize handle (or
      // dragging down into another lane during a move) moves the pointer
      // off the element that owns the ew-resize/grab cursor class, and the
      // browser falls back to whatever's underneath (often the plain
      // arrow), undercutting the whole point of a cursor that's supposed to
      // say "this is what's happening."
      document.body.style.cursor = mode === "move" ? "grabbing" : "ew-resize";

      function trackIndexFromClientY(clientY: number): number {
        if (!laneRect) return trackIndex;
        const row = Math.floor((clientY - laneRect.top) / rowHeight);
        return clamp(row, 0, Math.max(0, tracks.length - 1));
      }

      // Alt while dragging ignores the grid.
      function snapBeats(beats: number, altKey: boolean): number {
        return altKey ? beats : Math.round(beats / gridBeats) * gridBeats;
      }

      function cleanupCommon() {
        document.body.style.cursor = "";
        dragCleanupRef.current = null;
      }

      if (mode === "move") {
        // ---- Multi-clip move (§4.8) ----
        // §4.9's Alt-drag duplicate is gone: Alt is the app-wide "ignore the
        // grid" modifier now, and Ctrl+D / the menu's Duplicate remain.

        // Shift+click deletes, at the press, like a Shift+click on a wire
        // or an automation point: the whole selection when this clip is in
        // it, else this clip alone. No drag follows.
        if (e.shiftKey) {
          const pressedId = clipKeyId(key);
          deleteSelected(selectedIds.has(pressedId) ? selectedIds : new Set([pressedId]));
          cleanupCommon();
          return;
        }

        // Deciding the drag SET requires deciding selection FIRST, since
        // "every selected clip" (§4.8) means "whatever the selection is
        // AFTER this pointerdown's own click/toggle logic" — resolved
        // synchronously here (a plain local Set) rather than only through
        // setSelectedIds's async functional updater, specifically so the
        // very same drag-start can also read the result back immediately.
        // This loosens the OLD "any plain grab replaces the whole
        // selection" rule for exactly one case: grabbing a clip that's
        // ALREADY part of a multi-selection now keeps that selection intact
        // (so the whole set drags together) instead of always collapsing to
        // just the one clip under the pointer — that collapse is precisely
        // what made a multi-clip drag always "move one" before this step.
        const id = clipKeyId(key);
        if (!e.altKey && embedRef.current?.beginGroupDrag(e, id, original.startBeat)) {
          cleanupCommon();
          return;
        }
        let dragSelectedIds: Set<string>;
        if (selectedIds.has(id)) {
          dragSelectedIds = selectedIds; // §4.8 — drag the whole existing selection
        } else {
          dragSelectedIds = new Set([id]);
          setSelectedIds(dragSelectedIds);
        }

        const dragMembers = clipsForIds(tracks, dragSelectedIds).map(({ trackIndex: mTrack, clip: mClip }) => ({
          trackIndex: mTrack,
          original: mClip,
          key: clipKey(mTrack, mClip),
        }));

        // The clamp is computed ONCE, here, from the whole set's own
        // bounding span/track range — NOT per member below. Clamping each
        // member independently would silently collapse relative offsets the
        // instant the set's combined span touched either loop edge, which
        // is data loss, not a cosmetic bug (§4.8's own explicit warning).
        // `Math.max(minDelta, ...)` guards the degenerate case of a set that
        // doesn't even fit inside the loop — shouldn't normally arise, since
        // every member clip already had to fit to exist, but keeps the
        // clamp range from inverting into something undefined instead.
        const boundStart = Math.min(...dragMembers.map((m) => m.original.startBeat));
        const boundEnd = Math.max(...dragMembers.map((m) => m.original.startBeat + m.original.lengthBeats));
        const minTrackBound = Math.min(...dragMembers.map((m) => m.trackIndex));
        const maxTrackBound = Math.max(...dragMembers.map((m) => m.trackIndex));

        // Zero-delta initial preview — every member unchanged, matching the
        // pre-drag state exactly (the same "preview starts equal to
        // original" the old single-clip code implicitly had before any
        // pointermove).
        let previews = new Map<string, ClipDragPreview>(
          dragMembers.map((m) => [
            clipKeyId(m.key),
            { key: m.key, clip: m.original, mode, trackIndex: m.trackIndex, duplicate: false },
          ])
        );

        function recomputeMove(clientX: number, clientY: number, altKey: boolean) {
          const dxBeats = (clientX - startClientX) / pxPerBeat;
          const candidateTrackIndex = trackIndexFromClientY(clientY);

          // Snap anchored to the GRABBED clip's own position — it's the
          // piece actually under the cursor, so it's the one that should
          // visibly land on a grid line; every other member shifts by the
          // exact same delta and keeps whatever grid relationship it
          // already had (possibly off-grid), which is what "preserve
          // relative offsets" means in practice — no separate per-member
          // offset value is needed, one shared delta already implies it.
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
            // Just a click/toggle: selection above already applied.
            // Alt+click cuts the clip at the snapped pointer, as on every
            // Arrangement lane.
            if (e.altKey && laneRect) {
              const raw = (startClientX - laneRect.left) / pxPerBeat;
              splitClipOnClick(trackIndex, key, Math.round(raw / gridBeats) * gridBeats);
            }
            return;
          }

          const finalMembers = dragMembers.map((m) => {
            const p = previews.get(clipKeyId(m.key))!; // every member gets a preview on every recompute
            return { originTrackIndex: m.trackIndex, originKey: m.key, destTrackIndex: p.trackIndex, clip: p.clip };
          });

          // Every dropped clip overwrites what lies under it; the move
          // lifts the originals first.
          const landing = finalMembers.map((m) => ({ trackIndex: m.destTrackIndex, clip: m.clip }));
          const rest = tracks.map((t, i) => ({
            ...t,
            clips: t.clips.filter((c) => !finalMembers.some((m) => m.originTrackIndex === i && sameClipKey(c, i, m.originKey))),
          }));
          if (!landAndCommit(rest, landing)) return;
          // Re-key every dragged member the selection still points at —
          // the same re-keying the old single-clip path did, just applied
          // across however many members actually moved this time.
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

      // ---- resize-start / resize-end: unchanged single-clip contract ----
      // §4.8 is explicitly about the MOVE gesture only ("dragging with
      // three clips selected moves one") — a multi-clip trim has no
      // described clamp/offset semantic in this pass (each clip's own
      // source-availability bound differs from every other's), so trimming
      // stays scoped to the one edge actually grabbed, exactly as before
      // this step; the old "any plain grab replaces the selection" rule is
      // also left alone here, unlike the move branch above.
      let preview: AudioLoopClipDescriptor = original;
      setSelectedIds(new Set([clipKeyId(key)]));

      function recompute(clientX: number, altKey: boolean) {
        const dxBeats = (clientX - startClientX) / pxPerBeat;
        if (mode === "resize-end") {
          const maxLengthTimeline = Math.max(MIN_CLIP_LENGTH_BEATS, boundBeats - original.startBeat);
          // Also cap at how much source audio is actually left past this
          // clip's own trim point — sourceOffsetSeconds doesn't move in
          // this branch, only lengthBeats does, so the file itself is the
          // other bound (whichever's tighter). Without a resolved duration
          // yet, fall back to the timeline-only bound rather than blocking
          // the drag.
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
          // Can't trim the front edge further back than this clip's own
          // sourceOffsetSeconds allows — past that point there's no more
          // source audio before the trim to reveal, only silence the
          // waveform can't actually show (this is the front-edge twin of
          // resize-end's maxLengthSource above; it needs no waveform fetch
          // since sourceOffsetSeconds already IS "how much source precedes
          // this point").
          const minStartFromSource = original.startBeat - original.sourceOffsetSeconds / stretchSpb;
          const minStart = Math.max(0, minStartFromSource);
          const newStart = clamp(snapBeats(original.startBeat + dxBeats, altKey), minStart, end - MIN_CLIP_LENGTH_BEATS);
          const deltaBeats = newStart - original.startBeat;
          // Same stretchSpb, not secondsPerBeat, converting the drag's beat
          // delta back into source-seconds trimmed — minStartFromSource
          // above and this conversion are inverses of each other (one maps
          // existing sourceOffsetSeconds to a beat bound, the other maps a
          // beat delta back to sourceOffsetSeconds), so they must agree on
          // the same rate or dragging to the computed minStart would not
          // actually land on sourceOffsetSeconds == 0.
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
        if (!moved) return; // just a click: the selection above already applied
        // The trimmed clip overwrites what it now covers.
        if (!landAndCommit(tracksWithout(new Set([clipKeyId(key)])), [{ trackIndex, clip: preview }])) return;
        // A resize just changed this clip's own identity (startBeat, for a
        // front trim) — re-key the selection entry so it still points at
        // the clip that was actually selected, not a now-stale position.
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
    // eslint-disable-next-line react-hooks/exhaustive-deps -- commitTracks closes over `tracks`/nodeId already covered by nodeId/tracks deps; selectedIds is a genuine new read (§4.8's drag-set decision), not an oversight
    [tracks, loopLengthBeats, boundBeats, rowHeight, gridBeats, tempo, nodeId, pxPerBeat, waveforms, selectedIds, secondsPerBeat]
  );

  // Fade handle / fade-line dragging (AudioLoop editor Tier 1 §4.4) — the
  // two corner length handles and the fade wedge's own curve drag all share
  // this one function and, per this pass's own design constraint, the SAME
  // `liveDrag` preview state beginClipDrag's own move/resize drags above
  // already use, rather than inventing a second preview mechanism. Still
  // always a ONE-entry `Map` (this file's own header comment — "a fade drag
  // stays single-clip" even after §4.8 made `liveDrag` a map to support a
  // multi-clip move), so ClipBody's renderedClip()/sameClipKey() lookups
  // stay mode-agnostic and the cross-track ghost-overlay logic (gated on
  // `mode === "move"` alone) never fires for a fade drag at all — none of it
  // needed to change to pick up these four DragMode values. Unlike
  // beginClipDrag, there's no move/resize-mode branching to detect here —
  // the caller (ClipBody) already knows which of the four fade modes a
  // given handle/wedge means, since each is its own element with its own
  // onPointerDown.
  const beginFadeDrag = useCallback(
    (e: React.PointerEvent, trackIndex: number, clip: AudioLoopClipDescriptor, mode: FadeDragMode, svgRect: DOMRect | null) => {
      // Same right-click guard as beginClipDrag above (AudioLoop editor
      // Tier 1 §6 step 6) — a fade handle/wedge has no context menu of its
      // own, but the CLIP underneath it does, and this pointerdown must not
      // consume a right-click before it can bubble to that clip's own
      // onContextMenu.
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

      // Same "decide selection immediately on pointerdown" contract
      // beginClipDrag's own comment explains above — grabbing a fade handle
      // on an unselected clip selects it too, rather than silently editing
      // a clip that isn't even the one the inspector currently shows.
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

      // Curve-drag modes anchor `t` (the fade-local position along the
      // curve the drag grabbed) once, at pointerdown, from the wedge
      // <svg>'s own real on-screen rect — only VERTICAL movement bends the
      // curve afterward, same "the curve follows the cursor, x is locked
      // in" contract CurveLfoEditor.tsx's own beginSegmentDrag establishes
      // for its `segment.t`. `curveBaseValue` reads the CURRENT curve's
      // actual value at that t (fadeGainAt, unclamped — see its own
      // comment) rather than the raw click position, so a drag that starts
      // slightly off the drawn line doesn't jump the value the instant it
      // begins — same reasoning CurveLfoEditor's own `baseValue =
      // evaluateCurve(...)` follows.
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
          // clampFadeIn is what makes AudioLoop editor Tier 1 §2.2's
          // "fades overlap, multiply" branch UNREACHABLE from this drag —
          // the two handles can never cross, since fadeInBeats is always
          // clamped against THIS clip's own current fadeOutBeats.
          preview = { ...original, fadeInBeats: clampFadeIn(original, original.fadeInBeats + dxBeats) };
        } else if (mode === "fade-out") {
          const dxBeats = (clientX - startClientX) / pxPerBeat; // dragging the RIGHT handle LEFT grows the fade
          preview = { ...original, fadeOutBeats: clampFadeOut(original, original.fadeOutBeats - dxBeats) };
        } else {
          const deltaY = startClientY - clientY; // positive = dragged up, same "up = increase" convention Knob.tsx's own drag uses
          const targetValue = clamp(curveBaseValue + deltaY / FADE_CURVE_DRAG_RANGE_PX, 0, 1);
          const y0 = mode === "fade-in-curve" ? 0 : 1;
          const y1 = mode === "fade-in-curve" ? 1 : 0;
          // solveTensionForValue already clamps its own `t` away from the
          // 0/1 edges internally (numerical-stability guard on the solve
          // step, see its own comment) — no need to duplicate that here.
          // The outer [-1, 1] clamp mirrors CurveLfoEditor's own bound on a
          // dragged curve value; fadeInCurve/fadeOutCurve have no harder
          // structural limit (the backend's own fadeShape() clamps its
          // OUTPUT gain regardless of curve magnitude), this is purely
          // about keeping the drag itself sane.
          const newCurve = clamp(solveTensionForValue(curveT, y0, y1, targetValue), -1, 1);
          preview = mode === "fade-in-curve" ? { ...original, fadeInCurve: newCurve } : { ...original, fadeOutCurve: newCurve };
        }
      }

      // A fade drag always stays single-clip (this file's own header
      // comment) — still wrapped in a one-entry Map, matching the shape
      // every liveDrag reader now expects uniformly since §4.8's multi-clip
      // move.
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
        if (!moved) return; // just a click/toggle — selection above already applied, nothing to commit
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
    // eslint-disable-next-line react-hooks/exhaustive-deps -- commitTracks closes over `tracks`/nodeId/loopLengthBeats, all already covered by these deps (same set beginClipDrag's own callback above lists, minus gridBeats/tempo/waveforms, which this drag never reads)
    [tracks, loopLengthBeats, nodeId, pxPerBeat]
  );

  // Ctrl+click toggles a clip, Shift+click deletes it and Alt+click cuts it
  // (see beginClipDrag), the Arrangement panel's own gestures. Embedded, the arrangement takes
  // Ctrl first, so its selection can span every lane.
  function isToggleClick(e: React.PointerEvent): boolean {
    return e.ctrlKey || e.metaKey;
  }

  // A zone over the tracks, the Arrangement's: every clip it touches is
  // selected. Plain replaces the selection, Ctrl adds to it. A click
  // without a drag runs `onClick`, else clears the selection (plain only).
  // Embedded, the arrangement runs its own panel-wide zone instead.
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

  // Song mode moves the song end, like the Arrangement's End flag; a
  // looping node's flag is its loop length. One undo step on release.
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

  // Ctrl+wheel zoom, anchored under the cursor (the beat under the pointer
  // stays under the pointer) — same modifier convention browsers/most apps
  // reserve for "zoom this view" vs a plain wheel's "scroll it", so it can't
  // fight the panel's existing native scroll. The anchor math needs the
  // NEW pxPerBeat, which only exists after `zoom` state actually re-renders
  // — so the wheel handler only stashes what beat/cursor-offset to preserve,
  // and this effect (firing right after that re-render) applies the
  // resulting scrollLeft correction.
  const zoomAnchorRef = useRef<{ beat: number; cursorX: number } | null>(null);
  useEffect(() => {
    const anchor = zoomAnchorRef.current;
    const el = scrollContainerRef.current;
    if (!anchor || !el) return;
    zoomAnchorRef.current = null;
    el.scrollLeft = anchor.beat * pxPerBeat + LABEL_WIDTH - anchor.cursorX;
  }, [pxPerBeat]);

  // Wired via a native, non-passive addEventListener below rather than JSX's
  // onWheel — React attaches its own root "wheel" listener as PASSIVE, so
  // e.preventDefault() inside a synthetic onWheel handler is silently a
  // no-op (Chromium/WebView2 both honor the passive flag and just log a
  // warning), and the browser's own Ctrl+wheel page-zoom fires anyway on top
  // of this panel's zoom — the "zooms the whole window instead of just the
  // timeline" bug. A real DOM listener registered with { passive: false }
  // is the only way to actually suppress that native behavior.
  function handleWheelZoom(e: WheelEvent) {
    const el = scrollContainerRef.current;
    if (!el) return;
    // Shift+wheel scrolls time, as in the Arrangement. Chromium may already
    // have turned it into deltaX.
    if (e.shiftKey && !e.ctrlKey) {
      e.preventDefault();
      el.scrollLeft += e.deltaX !== 0 ? e.deltaX : e.deltaY;
      return;
    }
    if (!e.ctrlKey) return; // plain wheel: leave native scroll alone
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

  // --- right-click menus (AudioLoop editor Tier 1 §4.10) ---
  // Drawn with the Arrangement panel's ArrangementMenu, items built at the
  // click from the live tracks. A clip menu acts on the whole selection
  // when the clip is part of it, else on that clip alone (effectiveClipTargets),
  // without touching the selection. stopPropagation keeps the lane's own
  // "empty space" menu from replacing a clip's or a label's.
  function openMenu(e: React.MouseEvent, items: ArrangementMenuItem[]) {
    e.preventDefault();
    e.stopPropagation();
    setMenu({ x: e.clientX, y: e.clientY, items });
  }

  // A Color submenu that commits on a pick, plus "Default" to clear it.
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

  // Only a right-click on the lane itself, not on a clip inside it.
  function handleLaneContextMenu(e: React.MouseEvent<HTMLDivElement>) {
    if (e.target !== e.currentTarget) return;
    openMenu(e, [
      { label: "Paste at playhead", detail: "Ctrl+V", disabled: clipboardRef.current.length === 0, onSelect: () => pasteClipboard() },
      { label: "Select All", detail: "Ctrl+A", onSelect: selectAllClips },
      { label: "Add Track", separatorBefore: true, onSelect: () => void addAudioLoopTrack(nodeId) },
    ]);
  }

  // A clip's rename field is open while `renaming` names it.
  function isRenamingClip(trackIndex: number, clip: AudioLoopClipDescriptor): boolean {
    return renaming?.type === "clip" && sameClipKey(clip, trackIndex, renaming.key);
  }
  const startClipRename = useCallback((trackIndex: number, clip: AudioLoopClipDescriptor) => {
    setRenaming({ type: "clip", key: clipKey(trackIndex, clip) });
  }, []);

  // Docked: the Arrangement's pair of playhead lines. Embedded, the
  // arrangement draws its own and these refs stay unattached.
  const formatAt = useCallback((beat: number) => formatPosition(beat, arrangement, tempoMap), [arrangement, tempoMap]);
  const playhead = useEditorPlayhead({ nodeId, loopLengthBeats, songMode, pxPerBeat, scrollContainerRef, format: formatAt });

  // Is this clip being dragged right now (moved or trimmed)?
  function isLifted(trackIndex: number, clip: AudioLoopClipDescriptor): boolean {
    const id = clipKeyId(clipKey(trackIndex, clip));
    if ((embed?.dragDeltaBeats ?? 0) !== 0 && selectedIds.has(id)) return true;
    const preview = liveDrag?.get(id);
    return preview !== undefined && !preview.duplicate && (preview.mode === "move" || preview.mode.startsWith("resize"));
  }

  // Track labels and lanes: the whole editing surface, shared by the docked
  // editor and the arrangement embed. A label is an Arrangement lane label:
  // the track's colour as a stripe, its name, then M and S chips.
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
                {/* The two raw flags; the backend resolves them into one audibility. */}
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
                  // A clip crossing to another track, or an Alt-drag copy,
                  // is drawn by the ghost overlay below instead.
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
            {/* Ghosts: every Alt-drag copy and every clip crossing tracks. */}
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

  // Docked: a small Arrangement panel. Readouts and tools in the dock
  // header, then the timeline: the ruler pinned on top, the time grid
  // behind the tracks.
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
              className={chipButtonClass("neutral")}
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
            {/* Keeps the label column opaque under the last track. */}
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
