/**
 * Per-clip edits of an Audio Loop, shared by the docked editor and the
 * Arrangement panel's clip inspector so both change a clip the same way.
 * Pure: each edit maps one clip to its next version, and editClips applies
 * it to a set of clips by selection id. None of them moves a clip, so a
 * selection id (audioLoopClipId) survives every edit here.
 */
import { clamp } from "@/nodes/pianoRollShared";
import { audioLoopClipId, effectiveStretchSecondsPerBeat } from "@/nodes/audioLoopShared";
import type { AudioLoopClipDescriptor, AudioLoopTrackDescriptor } from "@/types";

export const MIN_CLIP_LENGTH_BEATS = 0.0625;
export const MIN_STRETCH_BPM = 20;
export const MAX_STRETCH_BPM = 400;
export const MIN_GAIN_DB = -60; // AudioLoopClipDescriptor::gainDb's range; -60 is silence
export const MAX_GAIN_DB = 12;
export const MIN_PITCH_SEMITONES = -24;
export const MAX_PITCH_SEMITONES = 24;
export const MIN_FADE_CURVE = -1;
export const MAX_FADE_CURVE = 1;

/** What an edit may need beyond the clip itself. */
export interface ClipEditContext {
  secondsPerBeat: number;
  boundBeats: number;                               // the furthest a clip may reach
  fileDuration: (path: string) => number | null;    // null while unknown
}

export type ClipEdit = (clip: AudioLoopClipDescriptor, ctx: ClipEditContext) => AudioLoopClipDescriptor;

// Each fade is clamped against the clip's own length and other fade, so the
// two can never overlap whatever the selection holds.
export function clampFadeIn(clip: AudioLoopClipDescriptor, beats: number): number {
  return clamp(beats, 0, Math.max(0, clip.lengthBeats - clip.fadeOutBeats));
}
export function clampFadeOut(clip: AudioLoopClipDescriptor, beats: number): number {
  return clamp(beats, 0, Math.max(0, clip.lengthBeats - clip.fadeInBeats));
}

// A stretch change keeps the clip's source span: the length in beats
// follows the new rate, so the box grows or shrinks with it.
function rescaleClipLength(c: AudioLoopClipDescriptor, updated: AudioLoopClipDescriptor, ctx: ClipEditContext): AudioLoopClipDescriptor {
  const oldSpb = effectiveStretchSecondsPerBeat(c, ctx.secondsPerBeat);
  const newSpb = effectiveStretchSecondsPerBeat(updated, ctx.secondsPerBeat);
  if (oldSpb === newSpb) return updated;
  const maxLength = Math.max(MIN_CLIP_LENGTH_BEATS, ctx.boundBeats - c.startBeat);
  return { ...updated, lengthBeats: clamp((c.lengthBeats * oldSpb) / newSpb, MIN_CLIP_LENGTH_BEATS, maxLength) };
}

export const clipEdits = {
  gain: (db: number): ClipEdit => (c) => ({ ...c, gainDb: clamp(db, MIN_GAIN_DB, MAX_GAIN_DB) }),
  fadeIn: (beats: number): ClipEdit => (c) => ({ ...c, fadeInBeats: clampFadeIn(c, beats) }),
  fadeOut: (beats: number): ClipEdit => (c) => ({ ...c, fadeOutBeats: clampFadeOut(c, beats) }),
  fadeInCurve: (curve: number): ClipEdit => (c) => ({ ...c, fadeInCurve: clamp(curve, MIN_FADE_CURVE, MAX_FADE_CURVE) }),
  fadeOutCurve: (curve: number): ClipEdit => (c) => ({ ...c, fadeOutCurve: clamp(curve, MIN_FADE_CURVE, MAX_FADE_CURVE) }),
  removeFades: (): ClipEdit => (c) => ({ ...c, fadeInBeats: 0, fadeOutBeats: 0 }),
  muted: (muted: boolean): ClipEdit => (c) => ({ ...c, muted }),
  pitch: (semitones: number): ClipEdit => (c) => ({ ...c, pitchSemitones: clamp(semitones, MIN_PITCH_SEMITONES, MAX_PITCH_SEMITONES) }),
  name: (name: string): ClipEdit => (c) => ({ ...c, name: name.trim() }),
  colour: (colour: string): ClipEdit => (c) => ({ ...c, colour }),
  stretchMode: (mode: number): ClipEdit => (c, ctx) => rescaleClipLength(c, { ...c, stretchMode: mode }, ctx),
  stretchBpm: (bpm: number): ClipEdit => (c, ctx) => rescaleClipLength(c, { ...c, stretchBpm: bpm }, ctx),
  // The same audible window keeps playing, backward: a reversed clip reads
  // a fully reversed copy of the file, so its offset mirrors. Left as is
  // while the file's duration is unknown.
  reversed: (reversed: boolean): ClipEdit => (c, ctx) => {
    if (c.reversed === reversed) return c;
    const duration = ctx.fileDuration(c.samplePath);
    const cutSeconds = c.lengthBeats * effectiveStretchSecondsPerBeat(c, ctx.secondsPerBeat);
    const offset = duration !== null ? clamp(duration - c.sourceOffsetSeconds - cutSeconds, 0, duration) : c.sourceOffsetSeconds;
    return { ...c, reversed, sourceOffsetSeconds: offset };
  },
};

/** `tracks` with `edit` applied to every clip whose selection id is in `ids`. */
export function editClips(
  tracks: AudioLoopTrackDescriptor[],
  ids: ReadonlySet<string>,
  edit: ClipEdit,
  ctx: ClipEditContext
): AudioLoopTrackDescriptor[] {
  return tracks.map((t, trackIndex) => ({
    ...t,
    clips: t.clips.map((c) => (ids.has(audioLoopClipId(trackIndex, c)) ? edit(c, ctx) : c)),
  }));
}

/** The value every clip shares, or null when they differ or there are none. */
export function commonValue<T>(clips: AudioLoopClipDescriptor[], read: (c: AudioLoopClipDescriptor) => T): T | null {
  if (clips.length === 0) return null;
  const first = read(clips[0]);
  return clips.every((c) => read(c) === first) ? first : null;
}

// Mirrors AudioLoopProcessor::maxClipsPerTrack: setTracks drops anything
// past it on the way to the audio thread, so every edit that can grow a
// track checks it first. Hand-synced (AGENTS.md gotcha #8).
export const MAX_CLIPS_PER_TRACK = 64;

/**
 * `c` with `span` cut out of it, audio kept in place: fully inside is
 * removed, one edge crossed is trimmed back, both crossed leaves two
 * pieces. A trailing piece pulls its source offset forward by the beats
 * cut off its front, at the clip's own stretch rate. Slivers shorter than
 * MIN_CLIP_LENGTH_BEATS are dropped. A cut edge is new, so its fade resets.
 */
export function cutClipSpan(
  c: AudioLoopClipDescriptor,
  span: { start: number; end: number },
  secondsPerBeat: number
): AudioLoopClipDescriptor[] {
  const end = c.startBeat + c.lengthBeats;
  if (end <= span.start + 1e-9 || c.startBeat >= span.end - 1e-9) return [c];
  const pieces: AudioLoopClipDescriptor[] = [];
  if (c.startBeat < span.start) {
    const length = span.start - c.startBeat;
    if (length >= MIN_CLIP_LENGTH_BEATS) pieces.push({ ...c, lengthBeats: length, fadeInBeats: Math.min(c.fadeInBeats, length), fadeOutBeats: 0 });
  }
  if (end > span.end) {
    const length = end - span.end;
    if (length >= MIN_CLIP_LENGTH_BEATS) {
      const spb = effectiveStretchSecondsPerBeat(c, secondsPerBeat);
      pieces.push({
        ...c,
        startBeat: span.end,
        lengthBeats: length,
        sourceOffsetSeconds: c.sourceOffsetSeconds + (span.end - c.startBeat) * spb,
        fadeInBeats: 0,
        fadeOutBeats: Math.min(c.fadeOutBeats, length),
      });
    }
  }
  return pieces;
}

/**
 * Drop `landing` clips onto `tracks`, the Arrangement's overwrite rule
 * (arrangementMath.ts landClips): whatever lies under a landing clip on
 * its track is cut away first, then the clip is added. Landing clips never
 * cut each other. `tracks` must not hold the landing clips yet. Null when a
 * track would pass MAX_CLIPS_PER_TRACK.
 */
export function landAudioClips(
  tracks: AudioLoopTrackDescriptor[],
  landing: { trackIndex: number; clip: AudioLoopClipDescriptor }[],
  secondsPerBeat: number
): AudioLoopTrackDescriptor[] | null {
  if (landing.length === 0) return tracks;
  const next = tracks.map((t, trackIndex) => {
    const arriving = landing.filter((l) => l.trackIndex === trackIndex).map((l) => l.clip);
    if (arriving.length === 0) return t;
    let kept = t.clips;
    for (const a of arriving) {
      const span = { start: a.startBeat, end: a.startBeat + a.lengthBeats };
      kept = kept.flatMap((c) => cutClipSpan(c, span, secondsPerBeat));
    }
    return { ...t, clips: [...kept, ...arriving] };
  });
  return next.some((t) => t.clips.length > MAX_CLIPS_PER_TRACK) ? null : next;
}
