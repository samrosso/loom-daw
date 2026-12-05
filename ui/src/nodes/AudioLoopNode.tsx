/**
 * Audio Loop node: a multitrack sample arrangement source.
 * Clip editing lives in AudioLoopEditor.tsx.
 * Each file's waveform is fetched once, not per clip.
 * The playhead is pushed by the backend, not derived.
 * Trigger, Hold and One-Shot modes ignore transport.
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

// Hand-synced with AudioLoopProcessor.h ids.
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

// One track's thumbnail. Unresolved clips show a block.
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

// Playhead over all rows, painted on the overlay.
// In arrangement mode it follows song position.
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
  // Placeholder exists only with tracks.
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
  // Thumbnails span the song; loop settings do nothing.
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
        {/* Unpadded inner div positions the playhead.
            Percent left on a padded box would drift. */}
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
