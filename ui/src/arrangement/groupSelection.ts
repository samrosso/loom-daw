/**
 * The Arrangement panel's selection across every lane kind. Switch and
 * automation clips live in the Arrangement; Audio Loop clips live on their
 * nodes and have no id, so they are picked by audioLoopClipId. Group edits
 * here return both sides, and the timeline commits them as one undo step
 * (ProjectController::setArrangementAndAudioLoops). Pure, no store access.
 */
import type { Arrangement, AudioLoopClipDescriptor, AudioLoopTrackDescriptor } from "@/types";
import { AUDIO_LOOP_SONG_MAX_BEATS, audioLoopClipId } from "@/nodes/audioLoopShared";
import { landAudioClips } from "@/nodes/audioLoopClipEdits";
import {
  clipEnd,
  clipRefKey,
  copyClips,
  deleteClips,
  findClip,
  landClips,
  moveClips,
  pasteClips,
  type ClipClipboard,
  type ClipRef,
} from "@/arrangement/arrangementMath";

/** Selected Audio Loop clips, by node. A node with nothing selected has no entry. */
export type AudioSelection = ReadonlyMap<number, Set<string>>;

export const NO_AUDIO_SELECTION: AudioSelection = new Map();

export interface Selection {
  clips: ClipRef[];
  audio: AudioSelection;
}

export type TracksOf = (nodeId: number) => AudioLoopTrackDescriptor[];

/** The Arrangement after an edit, every Audio Loop it changed, and the selection to show. */
export interface GroupEdit {
  arrangement: Arrangement;
  tracks: Map<number, AudioLoopTrackDescriptor[]>;
  selection: Selection;
}

/** Ctrl+C's clips: every offset, audio included, counts from the earliest clip of the whole set. */
export interface GroupClipboard extends ClipClipboard {
  audio: { nodeId: number; trackIndex: number; offset: number; clip: AudioLoopClipDescriptor }[];
}

/** One hit of the marquee or of a Ctrl+click. */
export type ClipHit = { kind: "lane"; ref: ClipRef } | { kind: "audio"; nodeId: number; id: string };

function selectedAudioClips(tracks: AudioLoopTrackDescriptor[], ids: Set<string>) {
  return tracks.flatMap((t, trackIndex) =>
    t.clips.filter((c) => ids.has(audioLoopClipId(trackIndex, c))).map((clip) => ({ trackIndex, clip }))
  );
}

/** How many places hold part of the selection: the lanes count as one, each Audio Loop as one. */
export function selectionPlaces(selection: Selection): number {
  return (selection.clips.length > 0 ? 1 : 0) + selection.audio.size;
}

/** `audio` without ids that no longer match a clip, after an undo or a track edit. */
export function liveAudioSelection(audio: AudioSelection, tracksOf: TracksOf): AudioSelection {
  const live = new Map<number, Set<string>>();
  for (const [nodeId, ids] of audio) {
    const kept = selectedAudioClips(tracksOf(nodeId), ids).map(({ trackIndex, clip }) => audioLoopClipId(trackIndex, clip));
    // Identical clips stacked at one spot share an id, so compare ids, not counts.
    if (kept.length > 0) live.set(nodeId, new Set(kept));
  }
  return live;
}

/** `base` plus `hits`: the marquee adds to what is selected, like Ctrl+click. */
export function addToSelection(base: Selection, hits: ClipHit[]): Selection {
  const clips = [...base.clips];
  const audio = new Map([...base.audio].map(([nodeId, ids]) => [nodeId, new Set(ids)]));
  const held = new Set(clips.map(clipRefKey));
  for (const hit of hits) {
    if (hit.kind === "lane") {
      if (held.has(clipRefKey(hit.ref))) continue;
      held.add(clipRefKey(hit.ref));
      clips.push(hit.ref);
    } else {
      audio.set(hit.nodeId, (audio.get(hit.nodeId) ?? new Set()).add(hit.id));
    }
  }
  return { clips, audio };
}

/** Ctrl+click: one clip in or out of the selection. */
export function toggleInSelection(base: Selection, hit: ClipHit): Selection {
  if (hit.kind === "lane") {
    const key = clipRefKey(hit.ref);
    const held = base.clips.some((r) => clipRefKey(r) === key);
    return { ...base, clips: held ? base.clips.filter((r) => clipRefKey(r) !== key) : [...base.clips, hit.ref] };
  }
  const ids = base.audio.get(hit.nodeId);
  if (!ids?.has(hit.id)) return addToSelection(base, [hit]);
  const audio = new Map(base.audio);
  const left = new Set(ids);
  left.delete(hit.id);
  if (left.size > 0) audio.set(hit.nodeId, left);
  else audio.delete(hit.nodeId);
  return { ...base, audio };
}

/** The selection's span in beats, or null when it holds no clip. */
function selectionBounds(a: Arrangement, selection: Selection, tracksOf: TracksOf): { start: number; end: number } | null {
  let start = Infinity;
  let end = -Infinity;
  const take = (s: number, e: number) => {
    start = Math.min(start, s);
    end = Math.max(end, e);
  };
  for (const r of selection.clips) {
    const clip = findClip(a, r.lane, r.clipId);
    if (clip) take(clip.start, clipEnd(clip));
  }
  for (const [nodeId, ids] of selection.audio)
    for (const { clip } of selectedAudioClips(tracksOf(nodeId), ids)) take(clip.startBeat, clip.startBeat + clip.lengthBeats);
  return start === Infinity ? null : { start, end };
}

/** `delta` kept so the whole block stays between beat 0 and the song limit. */
export function clampGroupDelta(a: Arrangement, selection: Selection, tracksOf: TracksOf, delta: number): number {
  const bounds = selectionBounds(a, selection, tracksOf);
  if (!bounds) return 0;
  return Math.max(-bounds.start, Math.min(AUDIO_LOOP_SONG_MAX_BEATS - bounds.end, delta));
}

/**
 * Drop the selected clips `delta` beats away. Every clip overwrites what
 * lies under it, same as a single drag, audio clips included (landAudioClips).
 * Null when a lane's or a track's clip limit cancels the drop.
 */
export function moveGroup(
  a: Arrangement,
  selection: Selection,
  tracksOf: TracksOf,
  delta: number,
  secondsPerBeat: number
): GroupEdit | null {
  const moved = moveClips(a, selection.clips, delta);
  const arrangement = landClips(a, moved, selection.clips);
  if (moved !== a && arrangement === a) return null;

  const tracks = new Map<number, AudioLoopTrackDescriptor[]>();
  const audio = new Map<number, Set<string>>();
  for (const [nodeId, ids] of selection.audio) {
    const nextIds = new Set<string>();
    const landing: { trackIndex: number; clip: AudioLoopClipDescriptor }[] = [];
    const rest = tracksOf(nodeId).map((t, trackIndex) => ({
      ...t,
      clips: t.clips.filter((c) => {
        if (!ids.has(audioLoopClipId(trackIndex, c))) return true;
        const shifted = { ...c, startBeat: c.startBeat + delta };
        landing.push({ trackIndex, clip: shifted });
        nextIds.add(audioLoopClipId(trackIndex, shifted));
        return false;
      }),
    }));
    const next = landAudioClips(rest, landing, secondsPerBeat);
    if (!next) return null;
    tracks.set(nodeId, next);
    audio.set(nodeId, nextIds);
  }
  return { arrangement, tracks, selection: { clips: selection.clips, audio } };
}

export function deleteGroup(a: Arrangement, selection: Selection, tracksOf: TracksOf): GroupEdit {
  const tracks = new Map<number, AudioLoopTrackDescriptor[]>();
  for (const [nodeId, ids] of selection.audio)
    tracks.set(
      nodeId,
      tracksOf(nodeId).map((t, trackIndex) => ({ ...t, clips: t.clips.filter((c) => !ids.has(audioLoopClipId(trackIndex, c))) }))
    );
  return {
    arrangement: selection.clips.length > 0 ? deleteClips(a, selection.clips) : a,
    tracks,
    selection: { clips: [], audio: NO_AUDIO_SELECTION },
  };
}

export function copyGroup(a: Arrangement, selection: Selection, tracksOf: TracksOf): GroupClipboard | null {
  const bounds = selectionBounds(a, selection, tracksOf);
  if (!bounds) return null;
  const board = copyClips(a, selection.clips);
  const shift = board ? board.start - bounds.start : 0;
  return {
    items: (board?.items ?? []).map((item) => ({ ...item, offset: item.offset + shift })),
    start: bounds.start,
    span: bounds.end - bounds.start,
    audio: [...selection.audio].flatMap(([nodeId, ids]) =>
      selectedAudioClips(tracksOf(nodeId), ids).map(({ trackIndex, clip }) => ({
        nodeId,
        trackIndex,
        offset: clip.startBeat - bounds.start,
        clip: { ...clip },
      }))
    ),
  };
}

/**
 * Paste `board` with its earliest clip at `at`. Every clip overwrites what
 * lies under it: lane clips through pasteClips, audio clips back on their
 * own track of their own node through landAudioClips, skipped when that
 * track is gone or full. Null when nothing landed.
 */
export function pasteGroup(
  a: Arrangement,
  board: GroupClipboard,
  tracksOf: TracksOf,
  at: number,
  secondsPerBeat: number
): GroupEdit | null {
  const { next, pasted } = pasteClips(a, board, at);

  const tracks = new Map<number, AudioLoopTrackDescriptor[]>();
  const audio = new Map<number, Set<string>>();
  for (const { nodeId, trackIndex, offset, clip } of board.audio) {
    const current = tracks.get(nodeId) ?? tracksOf(nodeId);
    if (trackIndex >= current.length) continue;
    const startBeat = Math.max(0, at + offset);
    if (startBeat + clip.lengthBeats > AUDIO_LOOP_SONG_MAX_BEATS) continue;
    const copy = { ...clip, startBeat };
    const landed = landAudioClips(current, [{ trackIndex, clip: copy }], secondsPerBeat);
    if (!landed) continue;
    tracks.set(nodeId, landed);
    audio.set(nodeId, (audio.get(nodeId) ?? new Set()).add(audioLoopClipId(trackIndex, copy)));
  }

  if (pasted.length === 0 && tracks.size === 0) return null;
  return { arrangement: next, tracks, selection: { clips: pasted, audio } };
}
