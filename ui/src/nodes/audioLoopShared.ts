/**
 * Waveform fetching shared by Audio Loop node and editor.
 * Whole-file peaks serve thumbnails and durations.
 * useClipWaveform fetches one zoom-sized window per clip.
 */
import { useEffect, useLayoutEffect, useRef, useState, type RefObject } from "react";
import { useGraphStore } from "@/store";
import { clamp } from "@/nodes/pianoRollShared";
import { trackColor } from "@/lib/trackColors";
import type { AudioLoopClipDescriptor, AudioLoopTrackDescriptor } from "@/types";

export type WaveformState = { minPeaks: number[]; maxPeaks: number[]; durationSeconds: number } | "loading" | "error";

// Coarse thumbnails. The editor shares it to reuse cache.
const WHOLE_FILE_BUCKETS = 128;

// Bucket range, within the native [16,4096] clamp.
const CLIP_MIN_BUCKETS = 64;
const CLIP_MAX_BUCKETS = 4096;

// Wide clips fetch near the viewport, in tiles.
// So panning refetches only at tile crossings.
const SPAN_TILE_PX = 1024;

function windowKey(path: string, startSeconds: number, endSeconds: number, buckets: number): string {
  return `${path}|${startSeconds}|${endSeconds}|${buckets}`;
}

function nextPowerOfTwo(n: number): number {
  return Math.pow(2, Math.ceil(Math.log2(Math.max(1, n))));
}

type ResolvedWaveformWindow = {
  minPeaks: number[];
  maxPeaks: number[];
  durationSeconds: number;
  windowStartSeconds: number;
  windowEndSeconds: number;
};
type CacheEntry = ResolvedWaveformWindow | "loading" | "error";

// Session-wide cache; "loading" entries dedupe in-flight fetches.
// Bounded: front-trim drags mint a key per pointermove.
// Insertion-order eviction; evicted entries just refetch.
const MAX_CACHE_ENTRIES = 400;
const waveformWindowCache = new Map<string, CacheEntry>();

function cacheSet(key: string, entry: CacheEntry) {
  waveformWindowCache.set(key, entry);
  while (waveformWindowCache.size > MAX_CACHE_ENTRIES) {
    const oldest = waveformWindowCache.keys().next();
    if (oldest.done) break;
    waveformWindowCache.delete(oldest.value);
  }
}

// Hooks joining an in-flight fetch need a re-render signal.
// Else copy/pasted clips would stay "loading".
const waveformSubscribers = new Set<() => void>();

function notifyWaveformSubscribers() {
  for (const notify of waveformSubscribers) notify();
}

function useWaveformSubscription() {
  const [, forceRender] = useState(0);
  useEffect(() => {
    const notify = () => forceRender((n) => n + 1);
    waveformSubscribers.add(notify);
    return () => {
      waveformSubscribers.delete(notify);
    };
  }, []);
}

// Fetches one window. path "" is a no-op.
function useWaveformWindow(path: string, startSeconds: number, endSeconds: number, buckets: number): CacheEntry | undefined {
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  const key = path ? windowKey(path, startSeconds, endSeconds, buckets) : "";
  useWaveformSubscription();

  useEffect(() => {
    if (!key || waveformWindowCache.has(key)) return;
    cacheSet(key, "loading");
    let cancelled = false;
    void getSampleWaveformWindow(path, startSeconds, endSeconds, buckets).then((wf) => {
      if (cancelled) {
        // Abandoned: drop "loading" so later requests proceed.
        if (waveformWindowCache.get(key) === "loading") waveformWindowCache.delete(key);
        return;
      }
      cacheSet(
        key,
        wf.ok
          ? {
              minPeaks: wf.minPeaks,
              maxPeaks: wf.maxPeaks,
              durationSeconds: wf.durationSeconds,
              windowStartSeconds: wf.windowStartSeconds,
              windowEndSeconds: wf.windowEndSeconds,
            }
          : "error"
      );
      notifyWaveformSubscribers();
    });
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [key, path, startSeconds, endSeconds, buckets, getSampleWaveformWindow]);

  return key ? waveformWindowCache.get(key) : undefined;
}

// One coarse waveform per unique path across tracks.
// Keyed by paths, so moves and trims never refetch.
export function useWholeFileWaveforms(
  tracks: AudioLoopTrackDescriptor[],
  buckets: number = WHOLE_FILE_BUCKETS
): Map<string, WaveformState> {
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  useWaveformSubscription();

  const paths = Array.from(new Set(tracks.flatMap((t) => t.clips.map((c) => c.samplePath)).filter(Boolean)));
  const pathsKey = paths.slice().sort().join("|");

  useEffect(() => {
    let cancelled = false;
    for (const path of paths) {
      const key = windowKey(path, 0, 0, buckets);
      if (waveformWindowCache.has(key)) continue;
      cacheSet(key, "loading");
      void getSampleWaveformWindow(path, 0, 0, buckets).then((wf) => {
        if (cancelled) {
          if (waveformWindowCache.get(key) === "loading") waveformWindowCache.delete(key);
          return;
        }
        cacheSet(
          key,
          wf.ok
            ? {
                minPeaks: wf.minPeaks,
                maxPeaks: wf.maxPeaks,
                durationSeconds: wf.durationSeconds,
                windowStartSeconds: wf.windowStartSeconds,
                windowEndSeconds: wf.windowEndSeconds,
              }
            : "error"
        );
        notifyWaveformSubscribers();
      });
    }
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [pathsKey, buckets, getSampleWaveformWindow]);

  const result = new Map<string, WaveformState>();
  for (const path of paths) {
    const entry = waveformWindowCache.get(windowKey(path, 0, 0, buckets));
    if (entry) result.set(path, entry);
  }
  return result;
}

// Source seconds per timeline beat for this clip.
// Matches lengthRatio in renderWindow(), AudioLoopProcessor.cpp.
// Natural mode ignores a stale stretchBpm.
export function effectiveStretchSecondsPerBeat(clip: AudioLoopClipDescriptor, secondsPerBeat: number): number {
  return clip.stretchMode !== 0 && clip.stretchBpm > 0 ? 60 / clip.stretchBpm : secondsPerBeat;
}

// Slices the clip's part of whole-file peaks.
// Used by thumbnails only.
// Reversed clips mirror the window and reverse peaks.
// Their offset refers to the reversed buffer.
export function sliceWaveformForClip(
  waveform: { minPeaks: number[]; maxPeaks: number[]; durationSeconds: number },
  clip: AudioLoopClipDescriptor,
  secondsPerBeat: number
): { minPeaks: number[]; maxPeaks: number[] } {
  const { minPeaks, maxPeaks, durationSeconds } = waveform;
  const n = maxPeaks.length;
  if (n === 0 || durationSeconds <= 0) return { minPeaks, maxPeaks };

  const cutSeconds = clip.lengthBeats * effectiveStretchSecondsPerBeat(clip, secondsPerBeat);
  const startSeconds = clip.reversed ? durationSeconds - clip.sourceOffsetSeconds - cutSeconds : clip.sourceOffsetSeconds;
  const endSeconds = startSeconds + cutSeconds;
  const startIndex = clamp(Math.floor((startSeconds / durationSeconds) * n), 0, n - 1);
  const endIndex = clamp(Math.ceil((endSeconds / durationSeconds) * n), startIndex + 1, n);

  const minSlice = minPeaks.slice(startIndex, endIndex);
  const maxSlice = maxPeaks.slice(startIndex, endIndex);
  if (clip.reversed) {
    minSlice.reverse();
    maxSlice.reverse();
  }
  return { minPeaks: minSlice, maxPeaks: maxSlice };
}

// Fractions of clip width the peaks cover.
export type ClipWaveformState = { minPeaks: number[]; maxPeaks: number[]; fromFrac: number; toFrac: number } | "loading" | "error";

/** Pixel span of the clip to draw. */
export type ClipSpanPx = { fromPx: number; toPx: number };

function horizontalScrollParent(el: HTMLElement): HTMLElement | null {
  for (let node = el.parentElement; node; node = node.parentElement) {
    const overflow = getComputedStyle(node).overflowX;
    if (overflow === "auto" || overflow === "scroll") return node;
  }
  return null;
}

/**
 * Part of a clip worth fetching, in tiles.
 * Null while a long clip is off screen.
 * `leftPx` is only a re-measure dependency.
 */
export function useVisibleClipSpan(ref: RefObject<HTMLElement | null>, widthPx: number, leftPx: number): ClipSpanPx | null {
  const windowed = widthPx > CLIP_MAX_BUCKETS;
  const [span, setSpan] = useState<ClipSpanPx | null>(null);

  // Layout effect avoids painting a stretched wrong frame.
  useLayoutEffect(() => {
    const el = ref.current;
    if (!windowed || !el) return;
    const scroller = horizontalScrollParent(el);
    if (!scroller) return;
    const measure = () => {
      const clip = el.getBoundingClientRect();
      const view = scroller.getBoundingClientRect();
      const margin = view.width / 2;
      const fromPx = Math.max(0, Math.floor((view.left - margin - clip.left) / SPAN_TILE_PX) * SPAN_TILE_PX);
      const toPx = Math.min(widthPx, Math.ceil((view.right + margin - clip.left) / SPAN_TILE_PX) * SPAN_TILE_PX);
      const next = toPx > fromPx ? { fromPx, toPx } : null;
      setSpan((prev) => (prev?.fromPx === next?.fromPx && prev?.toPx === next?.toPx ? prev : next));
    };
    measure();
    scroller.addEventListener("scroll", measure, { passive: true });
    const resize = new ResizeObserver(measure);
    resize.observe(scroller);
    return () => {
      scroller.removeEventListener("scroll", measure);
      resize.disconnect();
    };
  }, [ref, windowed, widthPx, leftPx]);

  return windowed ? span : { fromPx: 0, toPx: widthPx };
}

// Per-clip windowed peaks, sized to on-screen width.
// Buckets round to powers of two, limiting refetches.
//
// Reversed clips mirror the window and reverse peaks.
// So they draw nothing until the duration is known.
//
// Pass the rendered descriptor so trim drags track.
// `span` narrows long clips to near the viewport.
export function useClipWaveform(
  clip: AudioLoopClipDescriptor,
  secondsPerBeat: number,
  pxPerBeat: number,
  fileDurationSeconds: number | null,
  span: ClipSpanPx | null
): ClipWaveformState | undefined {
  const cutSeconds = clip.lengthBeats * effectiveStretchSecondsPerBeat(clip, secondsPerBeat);

  const clipWidthPx = Math.max(1, clip.lengthBeats * pxPerBeat);
  const fromPx = span ? clamp(span.fromPx, 0, clipWidthPx) : 0;
  const toPx = span ? clamp(span.toPx, fromPx, clipWidthPx) : 0;
  const fromFrac = fromPx / clipWidthPx;
  const toFrac = toPx / clipWidthPx;

  // Reversed: the left edge reads the later end.
  let startSeconds: number | null = null;
  if (!clip.reversed) {
    startSeconds = clip.sourceOffsetSeconds + fromFrac * cutSeconds;
  } else if (fileDurationSeconds !== null) {
    startSeconds = fileDurationSeconds - clip.sourceOffsetSeconds - toFrac * cutSeconds;
  }
  const endSeconds = startSeconds !== null ? startSeconds + (toFrac - fromFrac) * cutSeconds : null;

  const buckets = clamp(nextPowerOfTwo(toPx - fromPx), CLIP_MIN_BUCKETS, CLIP_MAX_BUCKETS);

  const path = startSeconds !== null && toPx > fromPx && clip.samplePath ? clip.samplePath : "";
  const state = useWaveformWindow(path, startSeconds ?? 0, endSeconds ?? 0, buckets);

  // Keep old peaks while a new window loads.
  // Else trim drags flicker every frame.
  const lastResolved = useRef<ClipWaveformState | null>(null);

  if (!state || state === "error") return lastResolved.current ?? state;
  if (state === "loading") return lastResolved.current ?? "loading";

  const resolved: ClipWaveformState = clip.reversed
    ? { minPeaks: state.minPeaks.slice().reverse(), maxPeaks: state.maxPeaks.slice().reverse(), fromFrac, toFrac }
    : { minPeaks: state.minPeaks, maxPeaks: state.maxPeaks, fromFrac, toFrac };
  lastResolved.current = resolved;
  return resolved;
}

// --- Arrangement mode: Audio Loop lanes ---
//
// With a lane, clips play once at song position.
// So views switch to the song timeline.

/** Selection id from position; changes on move. */
export function audioLoopClipId(trackIndex: number, clip: Pick<AudioLoopClipDescriptor, "startBeat" | "samplePath">): string {
  return `${trackIndex}:${clip.startBeat}:${clip.samplePath}`;
}

/** Own colour, else the index palette. */
export function audioLoopTrackColour(track: Pick<AudioLoopTrackDescriptor, "colour"> | undefined, trackIndex: number): string {
  return track?.colour || trackColor(trackIndex);
}

/** Own colour, else the track's. */
export function audioLoopClipColour(
  clip: Pick<AudioLoopClipDescriptor, "colour">,
  track: Pick<AudioLoopTrackDescriptor, "colour"> | undefined,
  trackIndex: number
): string {
  return clip.colour || audioLoopTrackColour(track, trackIndex);
}

/** Own name, else "Track N". */
export function audioLoopTrackName(track: Pick<AudioLoopTrackDescriptor, "name"> | undefined, trackIndex: number): string {
  return track?.name || `Track ${trackIndex + 1}`;
}

/** The file name at the end of a sample path. */
export function sampleFileName(path: string): string {
  const segments = path.split(/[\\/]/).filter(Boolean);
  return segments[segments.length - 1] ?? path;
}

/** Own name, else the file name. */
export function audioLoopClipName(clip: Pick<AudioLoopClipDescriptor, "name" | "samplePath">): string {
  return clip.name || sampleFileName(clip.samplePath);
}

/** The furthest beat any clip reaches. */
export function audioLoopContentEndBeats(tracks: AudioLoopTrackDescriptor[]): number {
  let end = 0;
  for (const t of tracks) for (const c of t.clips) end = Math.max(end, c.startBeat + c.lengthBeats);
  return end;
}

/** Mirrors arrangementLimits::maxSongBars. */
export const AUDIO_LOOP_SONG_MAX_BEATS = 9999 * 4;

/** Song end or last clip, in whole bars. */
export function audioLoopSongViewBeats(songEnd: number, tracks: AudioLoopTrackDescriptor[]): number {
  const end = Math.max(songEnd, audioLoopContentEndBeats(tracks), 4);
  return Math.ceil(end / 4 - 1e-6) * 4;
}

/** True with an Audio Loop lane. */
export function useAudioLoopInArrangement(nodeId: number): boolean {
  return useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "audioLoop" && l.nodeId === nodeId));
}
