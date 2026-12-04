/**
 * Shared between AudioLoopNode.tsx's compact per-track thumbnail and
 * AudioLoopEditor.tsx's big editor lane — both draw per-clip waveforms off
 * the same clip/track data and must fetch/dedupe identically, so that logic
 * lives here once rather than risking the two views drifting apart (same
 * rationale pianoRollShared.tsx gives for its own note-grid split).
 *
 * Two fetch shapes, both built on the same low-level `useWaveformWindow`
 * primitive and the same module-level cache (AudioLoop editor Tier 1 §3.6):
 * `useWholeFileWaveforms` (a coarse, whole-file peaks array per unique path
 * — what AudioLoopNode.tsx's thumbnails want, and what this panel itself
 * still needs for anything that only cares about a file's total duration:
 * sizing a freshly dropped clip, a resize handle's source-length bound) and
 * `useClipWaveform` (one exact, zoom-sized windowed fetch per clip — what
 * AudioLoopEditor.tsx's ClipBody draws). Replaces the old fixed-256-bucket
 * `useSampleWaveforms`, which fetched one whole-file array per path and
 * relied on `sliceWaveformForClip` (still here, still used by the thumbnail
 * path) to carve each clip's own portion out of it client-side.
 */
import { useEffect, useLayoutEffect, useRef, useState, type RefObject } from "react";
import { useGraphStore } from "@/store";
import { clamp } from "@/nodes/pianoRollShared";
import { trackColor } from "@/lib/trackColors";
import type { AudioLoopClipDescriptor, AudioLoopTrackDescriptor } from "@/types";

export type WaveformState = { minPeaks: number[]; maxPeaks: number[]; durationSeconds: number } | "loading" | "error";

// AudioLoopNode.tsx's compact thumbnails are a few pixels tall and gain
// nothing from more resolution than this — the same "coarse enough for a
// glance" choice the old fixed 256-bucket call made for the whole panel,
// picked lower here since the thumbnail itself renders far narrower.
// AudioLoopEditor.tsx's own whole-file lookups (duration for a freshly
// dropped clip, a resize handle's source-length bound) reuse this exact
// bucket count too, purely so the two views' cache entries coincide when
// both are mounted against the same path — the peaks themselves go unused
// there, only `durationSeconds` matters.
const WHOLE_FILE_BUCKETS = 128;

// A clip-sized windowed fetch is clamped to this range — the low end keeps
// even a very short/zoomed-out clip legible, the high end matches the
// native getSampleWaveformWindow's own [16,4096] clamp with headroom to
// spare (AudioLoop editor Tier 1 §3.2/§3.6).
const CLIP_MIN_BUCKETS = 64;
const CLIP_MAX_BUCKETS = 4096;

// A clip wider than CLIP_MAX_BUCKETS on screen fetches only the part near
// the viewport (useVisibleClipSpan), so a deep zoom keeps about one peak
// per pixel instead of stretching a few thousand over the whole clip. The
// span snaps out to SPAN_TILE_PX steps, so panning refetches only when it
// crosses a tile, not on every scrolled pixel.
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

// Module-level, shared by every hook below and reused across every panel
// open/close for the life of the session — scaled down to peak arrays
// instead of ProjectController::audioLoopSampleCache's own decoded audio.
// A cache entry also doubles as its own in-flight marker ("loading" is
// written before the fetch's promise resolves), so two components
// requesting the identical (path, window, buckets) key at once share one
// native round trip instead of racing two.
//
// Bounded, unlike the native-side sample cache it mirrors: a live front-
// trim drag moves sourceOffsetSeconds continuously, so useClipWaveform
// below mints a genuinely new key on every pointermove. That's what makes
// the drawn waveform track the drag (AudioLoop editor Tier 1 §3.6), but it
// also means an unbounded map would grow by one peak array per frame and
// never give any of it back. Plain insertion-order eviction, not a real
// LRU: anything evicted simply refetches on its next request, and the
// entries that matter (a settled arrangement's clips) are re-inserted the
// moment they're drawn again.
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

// Every hook currently waiting on any key. A cache entry is written by
// whichever hook actually issued the fetch, but a second hook that mounted
// while that fetch was already in flight took the `has(key)` early-out and
// so has no promise of its own to re-render on — without this it would sit
// on "loading" until something unrelated happened to re-render it. Two
// clips of the same file at the same span and zoom (a plain copy/paste)
// hit that case immediately, so it's the common path, not a corner.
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

// Low-level primitive: fetches (and caches) one waveform window.
// `path === ""` is a deliberate no-op — every caller uses this to mean
// "nothing to fetch yet" (see useClipWaveform's reversed-clip case below)
// rather than special-casing that outside the hook.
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
        // Nothing renders this window any more (the drag moved on before
        // the round trip landed) — drop the "loading" marker rather than
        // leaving a stuck entry no later request could get past.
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
    // eslint-disable-next-line react-hooks/exhaustive-deps -- `key` folds path/startSeconds/endSeconds/buckets into the real dependency
  }, [key, path, startSeconds, endSeconds, buckets, getSampleWaveformWindow]);

  return key ? waveformWindowCache.get(key) : undefined;
}

// Fetches one coarse whole-file waveform per unique sample path referenced
// by any clip across every track passed in — client-side dedup on top of
// the native decode call, so a 20-clip arrangement referencing 3 files
// fetches 3 windows, not 20. Keyed off `pathsKey` (the sorted, joined path
// set) rather than the `tracks` array itself so a clip MOVE/TRIM (which
// doesn't change which files are referenced) never re-fetches anything
// already resolved. `buckets` defaults to WHOLE_FILE_BUCKETS; callers that
// only want `durationSeconds` (AudioLoopEditor.tsx) can pass the same
// default to share cache entries with any mounted AudioLoopNode.tsx
// thumbnail for the same path.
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
    // eslint-disable-next-line react-hooks/exhaustive-deps -- pathsKey is the real dependency, see comment above
  }, [pathsKey, buckets, getSampleWaveformWindow]);

  const result = new Map<string, WaveformState>();
  for (const path of paths) {
    const entry = waveformWindowCache.get(windowKey(path, 0, 0, buckets));
    if (entry) result.set(path, entry);
  }
  return result;
}

// How many SOURCE seconds one TIMELINE beat of this clip's cut actually
// consumes — matches AudioLoopProcessor.cpp's renderWindow() corrected
// lengthRatio formula (Source/Nodes/AudioLoopProcessor.cpp) exactly:
// elapsed-source-seconds = elapsed-timeline-beats * (60/effectiveStretchBpm),
// which collapses to the plain project secondsPerBeat whenever the clip is
// Natural, or stretchBpm is unset/0 (bypass), or stretchBpm goes unread
// entirely — same "unset == matches project tempo" sentinel GraphTypes.h's
// AudioLoopClipDescriptor comment documents. Gated on stretchMode !== 0 the
// same way the C++ side gates ratio computation, so a clip left in Natural
// mode with a stale stretchBpm from a prior algorithm selection still
// behaves identically to today (Natural never looks at stretchBpm). Used
// both for slicing the waveform preview (below) and for AudioLoopEditor.tsx's
// own resize-drag bounds, so the two can't compute a stretched clip's
// source-consumption rate two different ways.
export function effectiveStretchSecondsPerBeat(clip: AudioLoopClipDescriptor, secondsPerBeat: number): number {
  return clip.stretchMode !== 0 && clip.stretchBpm > 0 ? 60 / clip.stretchBpm : secondsPerBeat;
}

// A clip only ever plays a [sourceOffsetSeconds, sourceOffsetSeconds + cut]
// slice of the whole-file waveform useWholeFileWaveforms resolves (bucket
// index proportional to time across the FILE, not the clip — see
// SampleWaveformWindow's own comment in types.ts) — AudioLoopNode.tsx's
// TrackThumbnail needs only that slice, stretched to fill the clip's own
// rect, rather than the whole file squeezed into it. AudioLoopEditor.tsx's
// own ClipBody no longer needs this — its per-clip fetch (useClipWaveform
// below) already asks the native side for exactly this span, so there's
// nothing left to slice out client-side. Kept here (not deleted) because
// the thumbnail path still works off one coarse whole-file array per path,
// same reason useWholeFileWaveforms itself is shared: so the two views
// can't drift apart. A plain index slice (no resampling/interpolation) —
// good enough even for a very short clip against a long file. The "cut"
// duration is lengthBeats at effectiveStretchSecondsPerBeat, not the raw
// project secondsPerBeat — see that function's own comment.
//
// Reversed clips (ProjectController::resolveAudioLoopTracks resolves them
// against a fully time-reversed copy of the source buffer) still store
// sourceOffsetSeconds measured against THAT reversed buffer — same "offset
// from whichever buffer is actually playing" contract AudioLoopEditor.tsx's
// own changeReversed() relies on. This waveform is fetched from the plain
// forward file, though, so the equivalent forward-time window is the mirror
// image (`duration - offset - cut`), and the sliced peaks are reversed in
// array order too so the drawn shape actually reads left-to-right as
// "backward," not just a forward shape sourced from a shifted position.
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

// `fromFrac`/`toFrac`: the part of the clip's width the peaks cover, 0..1.
export type ClipWaveformState = { minPeaks: number[]; maxPeaks: number[]; fromFrac: number; toFrac: number } | "loading" | "error";

/** Pixels from the clip's left edge: the part of it to draw. */
export type ClipSpanPx = { fromPx: number; toPx: number };

function horizontalScrollParent(el: HTMLElement): HTMLElement | null {
  for (let node = el.parentElement; node; node = node.parentElement) {
    const overflow = getComputedStyle(node).overflowX;
    if (overflow === "auto" || overflow === "scroll") return node;
  }
  return null;
}

/**
 * The part of a clip worth fetching peaks for: all of it while it fits
 * CLIP_MAX_BUCKETS, else what lies within half a viewport of the visible
 * area, in whole tiles. Null while a long clip is fully off screen, so it
 * fetches nothing. `leftPx` is only a dependency: a moved clip re-measures.
 */
export function useVisibleClipSpan(ref: RefObject<HTMLElement | null>, widthPx: number, leftPx: number): ClipSpanPx | null {
  const windowed = widthPx > CLIP_MAX_BUCKETS;
  const [span, setSpan] = useState<ClipSpanPx | null>(null);

  // Layout effect: the first windowed frame already has its span, so a
  // zoom step never paints the waveform stretched over the wrong part.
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

// AudioLoopEditor.tsx's ClipBody: one windowed peaks fetch per clip, sized
// to the clip's own on-screen width and its own [sourceOffsetSeconds,
// sourceOffsetSeconds + cut] source span — the native side now buckets an
// arbitrary window directly, so there's no need to fetch the whole file and
// slice it client-side the way sliceWaveformForClip (above) still does for
// the thumbnail path. `buckets` is quantized to the next power of two so a
// clip only refetches when a zoom step actually crosses a po2 boundary, not
// on every pixel of zoom change — and panning never touches width/offset at
// all, so it never refetches either (AudioLoop editor Tier 1 §3.6).
//
// A reversed clip's `sourceOffsetSeconds` is measured against the fully
// time-reversed buffer resolveAudioLoopSample() builds for it
// (ProjectController.cpp), but getSampleWaveformWindow always decodes the
// plain forward file — so the equivalent forward-time window is the mirror
// image (`duration - offset - cut`, same formula sliceWaveformForClip
// above uses), and the fetched peaks are reversed in array order afterward
// so the shape still reads left-to-right as "backward." That mirroring
// needs the file's total duration, so a reversed clip renders nothing
// (returns undefined) until `fileDurationSeconds` is known — in practice
// already true by the time this runs, since the panel resolves it for
// every referenced path via useWholeFileWaveforms up front.
//
// Called with the clip's currently RENDERED descriptor (the live front-trim
// drag preview when one is in flight, the plain descriptor otherwise) so a
// drag that moves `sourceOffsetSeconds` keeps requesting the matching
// window and the drawn waveform tracks it — see AudioLoop editor Tier 1's
// own note that this is accepted, measured-later request volume, same as
// the zoom-quantization tradeoff just above.
//
// `span` (useVisibleClipSpan) narrows a long clip at deep zoom to the part
// near the viewport. A full span asks for exactly the window it always did.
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

  // A reversed clip draws its source backward, so the span's left edge
  // reads from the later end of the forward window.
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

  // Keeps this clip's last resolved peaks on screen while a NEW window is
  // still in flight. A front-trim drag changes the requested span every
  // pointermove, so without this the clip would blink back to its empty
  // "loading" body on every frame of the drag — the shape shown is one
  // round trip stale for a few frames, which reads as smooth, where a
  // flicker reads as broken.
  const lastResolved = useRef<ClipWaveformState | null>(null);

  if (!state || state === "error") return lastResolved.current ?? state;
  if (state === "loading") return lastResolved.current ?? "loading";

  const resolved: ClipWaveformState = clip.reversed
    ? { minPeaks: state.minPeaks.slice().reverse(), maxPeaks: state.maxPeaks.slice().reverse(), fromFrac, toFrac }
    : { minPeaks: state.minPeaks, maxPeaks: state.maxPeaks, fromFrac, toFrac };
  lastResolved.current = resolved;
  return resolved;
}

// --- Arrangement mode (Audio Loop lanes) ---
//
// An AudioLoop with an Audio Loop lane in the arrangement plays its clips
// once at their song position (AudioLoopProcessor::setArrangementMode), so
// every view of it switches from the loop timeline to the song timeline.

/**
 * A clip's selection id. Clips have no id of their own, so this is where
 * the clip sits: it changes when the clip moves.
 */
export function audioLoopClipId(trackIndex: number, clip: Pick<AudioLoopClipDescriptor, "startBeat" | "samplePath">): string {
  return `${trackIndex}:${clip.startBeat}:${clip.samplePath}`;
}

/** A track's colour: its own, else the per-index palette. */
export function audioLoopTrackColour(track: Pick<AudioLoopTrackDescriptor, "colour"> | undefined, trackIndex: number): string {
  return track?.colour || trackColor(trackIndex);
}

/** A clip's colour: its own, else its track's. */
export function audioLoopClipColour(
  clip: Pick<AudioLoopClipDescriptor, "colour">,
  track: Pick<AudioLoopTrackDescriptor, "colour"> | undefined,
  trackIndex: number
): string {
  return clip.colour || audioLoopTrackColour(track, trackIndex);
}

/** A track's label: its own name, else "Track N". */
export function audioLoopTrackName(track: Pick<AudioLoopTrackDescriptor, "name"> | undefined, trackIndex: number): string {
  return track?.name || `Track ${trackIndex + 1}`;
}

/** The file name at the end of a sample path. */
export function sampleFileName(path: string): string {
  const segments = path.split(/[\\/]/).filter(Boolean);
  return segments[segments.length - 1] ?? path;
}

/** A clip's label: its own name, else its sample's file name. */
export function audioLoopClipName(clip: Pick<AudioLoopClipDescriptor, "name" | "samplePath">): string {
  return clip.name || sampleFileName(clip.samplePath);
}

/** The furthest beat any clip reaches. */
export function audioLoopContentEndBeats(tracks: AudioLoopTrackDescriptor[]): number {
  let end = 0;
  for (const t of tracks) for (const c of t.clips) end = Math.max(end, c.startBeat + c.lengthBeats);
  return end;
}

/** Mirrors arrangementLimits::maxSongBars: the furthest a clip can go in arrangement mode. */
export const AUDIO_LOOP_SONG_MAX_BEATS = 9999 * 4;

/** Beats the song timeline shows for an AudioLoop: the song end or the last clip, whole bars, at least one. */
export function audioLoopSongViewBeats(songEnd: number, tracks: AudioLoopTrackDescriptor[]): number {
  const end = Math.max(songEnd, audioLoopContentEndBeats(tracks), 4);
  return Math.ceil(end / 4 - 1e-6) * 4;
}

/** True while `nodeId` has an Audio Loop lane in the arrangement. */
export function useAudioLoopInArrangement(nodeId: number): boolean {
  return useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "audioLoop" && l.nodeId === nodeId));
}
