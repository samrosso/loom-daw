/**
 * The Audio Loop node — a multitrack sample arrangement source
 * (Source/Nodes/AudioLoopProcessor.h): one MIDI In (ignored in Global
 * trigger mode), one master "Audio Out" mixdown, plus one Audio Out per
 * track, grown/shrunk live via the "Edit" button's panel (addAudioLoopTrack/
 * removeAudioLoopTrack, GraphModel.h).
 *
 * Editing clips (dragging samples onto tracks, moving/trimming/deleting
 * them) is entirely the "Edit" button's job — AudioLoopEditor.tsx, opened
 * in the docked bottom panel (EditorPanel.tsx), same "compact node stays
 * read-mostly, the panel owns real manipulation" split
 * PianoRollNode.tsx/PianoRollEditor.tsx already establish. This node itself
 * only exposes: a loop-length field, Loop Mode / Trigger Mode selectors
 * (AudioLoopProcessor::loopModeParamId/triggerModeParamId — plain stepped
 * params, but rendered as bespoke <select>s rather than through DeviceNode's
 * generic ParamKnob, since a compact node header has no room for two knobs),
 * and one static per-track waveform thumbnail row apiece, all under one
 * shared playhead line (AudioLoopPlayhead below) spanning every track.
 *
 * Waveform thumbnails: unlike Sampler (one sample per node), a track here
 * can reference many different files across its clips, and the same file
 * commonly repeats across clips/tracks/nodes — fetched once per unique path
 * (bridge.getSampleWaveformWindow, whole file at a coarse bucket count,
 * client-side deduped on top of the native decode call — see
 * audioLoopShared.ts's useWholeFileWaveforms) rather than once per clip. The
 * playhead itself can't
 * be derived client-side from ppqPosition the way PianoRollNode's own is
 * (see AudioLoopProcessor.h's class comment: Trigger/Hold/One-Shot are
 * transport-independent by design) — it's pushed instead
 * (bridge.onAudioLoopPlayback, ~30Hz, store.ts's audioLoopPlayback slice).
 */
import { memo, useLayoutEffect, useRef } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { tokenColor } from "@/live/overlay/slotStyle";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { clamp } from "@/nodes/pianoRollShared";
import {
  audioLoopClipColour,
  audioLoopSongViewBeats,
  sliceWaveformForClip,
  useAudioLoopInArrangement,
  useWholeFileWaveforms,
  type WaveformState,
} from "@/nodes/audioLoopShared";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import type { AudioLoopTrackDescriptor, PortDescriptor } from "@/types";
import { Select } from "@/lib/Select";

// Source/Nodes/AudioLoopProcessor.h's own constexpr ids, hand-synced — same
// "no shared schema" precedent LfoNode.tsx/SamplerNode.tsx's own param-id
// constants note.
const LOOP_MODE_PARAM_ID = 1;
const TRIGGER_MODE_PARAM_ID = 2;

const LOOP_MODE_OPTIONS = [
  { value: 0, label: "Loop" },
  { value: 1, label: "One-Shot" },
];
const TRIGGER_MODE_OPTIONS = [
  { value: 0, label: "Global" },
  { value: 1, label: "Trigger" },
  { value: 2, label: "Hold" },
];

const TRACK_HEIGHT = 18;
const TRACK_GAP = 2;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// One track's own thumbnail — a small canvas strip, each clip drawn as a
// positioned block with its own decoded waveform inside once loaded (the
// shared lib/viz column renderer). A clip whose waveform hasn't resolved yet
// (or never will — an unreadable/missing file) still shows as a plain
// translucent block, so the arrangement's overall shape reads immediately
// without waiting on every fetch. Colored per clip (audioLoopClipColour: its
// own, else its track's) rather than the audio signal's cyan so a
// multi-track arrangement reads at a glance — same palette
// AudioLoopEditor.tsx's ClipBody uses for the big editor. A list row, so it
// keeps its own small height rather than a VIZ_HEIGHT.
function TrackThumbnail({
  track,
  trackIndex,
  loopLengthBeats,
  waveforms,
  secondsPerBeat,
}: {
  track: AudioLoopTrackDescriptor;
  trackIndex: number;
  loopLengthBeats: number;
  waveforms: Map<string, WaveformState>;
  secondsPerBeat: number;
}) {
  return (
    <VizCanvas
      height={TRACK_HEIGHT}
      hoverLabels={false}
      className="audio-loop-node__track-svg"
      deps={[track, trackIndex, loopLengthBeats, waveforms, secondsPerBeat]}
      draw={({ ctx, box }) => {
        vizZeroLine(ctx, box, box.y + box.h / 2);
        const px = devicePx(ctx);
        for (const clip of track.clips) {
          const left = box.x + clamp(clip.startBeat / loopLengthBeats, 0, 1) * box.w;
          const width = Math.max(px, (clip.lengthBeats / loopLengthBeats) * box.w);
          const wf = waveforms.get(clip.samplePath);
          const resolved = wf && wf !== "loading" && wf !== "error" ? wf : null;
          const slice = resolved ? sliceWaveformForClip(resolved, clip, secondsPerBeat) : null;
          const color = audioLoopClipColour(clip, track, trackIndex);
          ctx.save();
          ctx.fillStyle = color;
          ctx.globalAlpha = 0.1;
          ctx.fillRect(left, box.y, width, box.h);
          ctx.globalAlpha = 0.5;
          ctx.strokeStyle = color;
          ctx.lineWidth = px;
          ctx.strokeRect(left + px / 2, box.y + px / 2, width - px, box.h - px);
          ctx.restore();
          if (slice)
            vizWaveform(ctx, { x: left, y: box.y, w: width, h: box.h }, slice.minPeaks, slice.maxPeaks, {
              color,
              margin: 1,
              gain: Math.pow(10, clip.gainDb / 20),
            });
        }
      }}
    />
  );
}

// One shared playhead line spanning every track row. The placeholder is a
// static full-width, full-height box; the 1.5px line is painted on the live
// overlay at the live position along it. In arrangement mode the node
// publishes no loop position: the line is the song position over
// `songViewBeats` instead, shown only while playing.
function AudioLoopPlayhead({
  nodeId,
  trackCount,
  songViewBeats,
}: {
  nodeId: number;
  trackCount: number;
  songViewBeats: number | null;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const last = useRef(-1);
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const songRef = useRef({ songViewBeats, isPlaying });
  songRef.current = { songViewBeats, isPlaying };

  const { remeasure } = useLiveSlot({
    kind: "playhead.audioLoop",
    sources:
      songViewBeats !== null ? [{ channel: "transport", key: "ppqPosition" }] : [{ channel: "audioLoopPlayback", key: nodeId }],
    parts: () => [ref.current],
    draw(ctx, [part]) {
      const song = songRef.current;
      const position =
        song.songViewBeats !== null
          ? song.isPlaying
            ? (liveStore.get("transport", "ppqPosition") ?? 0) / song.songViewBeats
            : -1
          : liveStore.get("audioLoopPlayback", nodeId) ?? -1;
      last.current = position;
      if (position < 0 || part.w <= 0) return;
      ctx.fillStyle = tokenColor("neutral-100", 0.85);
      ctx.fillRect(part.x + clamp(position, 0, 1) * part.w, part.y, 1.5, part.h);
    },
    debug: () => last.current,
  });
  // The placeholder only exists while there are tracks.
  useLayoutEffect(() => {
    remeasure();
  }, [trackCount, remeasure]);
  if (trackCount === 0) return null;

  return (
    <div
      ref={ref}
      className="audio-loop-node__playhead"
      style={{ height: trackCount * (TRACK_HEIGHT + TRACK_GAP) - TRACK_GAP }}
    />
  );
}

function AudioLoopNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const tracks = data.audioLoopTracks ?? [];
  const loopLengthBeats = data.audioLoopLengthBeats ?? 16;
  // Arrangement mode: the thumbnails span the song, the loop length and
  // modes do nothing.
  const inArrangement = useAudioLoopInArrangement(nodeId);
  const songEnd = useGraphStore((s) => s.arrangement.songEnd);
  const songViewBeats = inArrangement ? audioLoopSongViewBeats(songEnd, tracks) : null;
  const timelineBeats = songViewBeats ?? loopLengthBeats;

  const loopModeValue = data.params.find((p) => p.id === LOOP_MODE_PARAM_ID)?.value ?? 0;
  const triggerModeValue = data.params.find((p) => p.id === TRIGGER_MODE_PARAM_ID)?.value ?? 0;

  const setAudioLoopTracks = useGraphStore((s) => s.setAudioLoopTracks);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  const tempo = useGraphStore((s) => s.tempo);
  const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
  const waveforms = useWholeFileWaveforms(tracks);

  function changeLoopLength(beats: number) {
    if (!Number.isFinite(beats) || beats <= 0) return;
    void setAudioLoopTracks(nodeId, tracks, beats);
  }

  return (
    <div
      className={`audio-loop-node node-box ${selected ? "node-box--selected" : ""}`}
    >
      <div className="audio-loop-node__header node-box__header">
        <NodeTitle
          nodeId={nodeId}
          name={data.name}
          fallback="Audio Loop"
          className="audio-loop-node__title"
        />
        <LengthField
          beats={loopLengthBeats}
          onChange={changeLoopLength}
          min={SIXTEENTH_BEATS}
          disabled={inArrangement}
          className="audio-loop-node__length-field"
        />
        <button
          type="button"
          onClick={() => openNodeEditor(nodeId, "audioLoop")}
          className={chipButtonClass("neutral", "audio-loop-node__edit-button")}
          title="Open the track arrangement editor"
        >
          Edit
        </button>
      </div>

      <div className="audio-loop-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="audio-loop-node__tracks-wrap">
        {/* Positioning root for AudioLoopPlayhead is this UNPADDED inner div,
            not the padded one above — a percentage `left` on an absolutely
            positioned child resolves against its containing block's padding
            box, which would be wider than the content box the track SVGs
            below actually lay out in (they're inset by the padding), so the
            playhead would drift left of where the tracks really are. Kept
            as a nested div rather than moving the padding elsewhere so the
            padded box's visual appearance (and the empty-state message's
            centering within it) doesn't change. */}
        <div className="audio-loop-node__tracks-grid" style={{ display: "grid", rowGap: TRACK_GAP }}>
          {tracks.length === 0 && (
            <div className="audio-loop-node__empty-message">No tracks — open Edit to add one</div>
          )}
          {tracks.map((track, i) => (
            <TrackThumbnail
              key={i}
              track={track}
              trackIndex={i}
              loopLengthBeats={timelineBeats}
              waveforms={waveforms}
              secondsPerBeat={secondsPerBeat}
            />
          ))}
          <AudioLoopPlayhead nodeId={nodeId} trackCount={tracks.length} songViewBeats={songViewBeats} />
        </div>
      </div>

      {inArrangement ? (
        <div className="audio-loop-node__modes audio-loop-node__modes--song">
          <span
            className={chipButtonClass("selected", "audio-loop-node__song-badge")}
            title="In the arrangement: every clip plays once at its place in the song. Remove it from the arrangement to loop again."
          >
            Arrangement
          </span>
          <span className="audio-loop-node__song-text">Plays on the song timeline</span>
        </div>
      ) : (
      <div className="audio-loop-node__modes">
        <div className="audio-loop-node__mode-label">
          Loop Mode
          <Select
            value={loopModeValue}
            options={LOOP_MODE_OPTIONS}
            onChange={(v) => void setParamValue(nodeId, LOOP_MODE_PARAM_ID, v)}
            className="select--compact audio-loop-node__mode-select"
          />
        </div>
        <div className="audio-loop-node__mode-label">
          Trigger
          <Select
            value={triggerModeValue}
            options={TRIGGER_MODE_OPTIONS}
            onChange={(v) => void setParamValue(nodeId, TRIGGER_MODE_PARAM_ID, v)}
            className="select--compact audio-loop-node__mode-select"
          />
        </div>
      </div>
      )}
    </div>
  );
}

export const AudioLoopNode = memo(AudioLoopNodeImpl);
