/**
 * Pure selection across lane kinds.
 * Audio Loop clips have no id: see audioLoopClipId.
 * Group edits return both sides for one undo step.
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

/** Nodes with nothing selected have no entry. */
export type AudioSelection = ReadonlyMap<number, Set<string>>;

export const NO_AUDIO_SELECTION: AudioSelection = new Map();

export interface Selection {
  clips: ClipRef[];
  audio: AudioSelection;
}

export type TracksOf = (nodeId: number) => AudioLoopTrackDescriptor[];

/** Edit result, changed Audio Loops and new selection. */
export interface GroupEdit {
  arrangement: Arrangement;
  tracks: Map<number, AudioLoopTrackDescriptor[]>;
  selection: Selection;
}

/** Offsets count from the whole set's earliest clip. */
export interface GroupClipboard extends ClipClipboard {
  audio: { nodeId: number; trackIndex: number; offset: number; clip: AudioLoopClipDescriptor }[];
}

/** One marquee or Ctrl+click hit. */
export type ClipHit = { kind: "lane"; ref: ClipRef } | { kind: "audio"; nodeId: number; id: string };

function selectedAudioClips(tracks: AudioLoopTrackDescriptor[], ids: Set<string>) {
  return tracks.flatMap((t, trackIndex) =>
    t.clips.filter((c) => ids.has(audioLoopClipId(trackIndex, c))).map((clip) => ({ trackIndex, clip }))
  );
}

/** All lanes count once, each Audio Loop once. */
export function selectionPlaces(selection: Selection): number {
  return (selection.clips.length > 0 ? 1 : 0) + selection.audio.size;
}

/** Drops ids gone after undo or track edits. */
export function liveAudioSelection(audio: AudioSelection, tracksOf: TracksOf): AudioSelection {
  const live = new Map<number, Set<string>>();
  for (const [nodeId, ids] of audio) {
    const kept = selectedAudioClips(tracksOf(nodeId), ids).map(({ trackIndex, clip }) => audioLoopClipId(trackIndex, clip));
    // Stacked identical clips share ids: compare ids, not counts.
    if (kept.length > 0) live.set(nodeId, new Set(kept));
  }
  return live;
}

/** The marquee adds, like Ctrl+click. */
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

/** Ctrl+click toggle. */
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

/** In beats, null when empty. */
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

/** Keeps the block between 0 and the limit. */
export function clampGroupDelta(a: Arrangement, selection: Selection, tracksOf: TracksOf, delta: number): number {
  const bounds = selectionBounds(a, selection, tracksOf);
  if (!bounds) return 0;
  return Math.max(-bounds.start, Math.min(AUDIO_LOOP_SONG_MAX_BEATS - bounds.end, delta));
}

/** Overwrites what lies under. Null past a clip limit. */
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
 * Overwrites on paste. Audio returns to its own track.
 * Gone or full tracks are skipped. Null if nothing landed.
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
