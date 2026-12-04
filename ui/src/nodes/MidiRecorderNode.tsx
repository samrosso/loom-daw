/**
 * The MIDI Recorder node — bespoke component (not DeviceNode's generic
 * path): RecorderNode.tsx's arm/record UI + take history (this node shares
 * its exact arm/transport lifecycle — see Source/Nodes/MidiRecorderProcessor.h)
 * plus a passive preview of the latest take. There is no note editor here:
 * a take worth editing goes through "To Piano Roll", which drops a new
 * PianoRoll node holding it (ProjectController::
 * createPianoRollFromMidiRecorderTake), edited there like any other roll.
 *
 * MIDI In -> MIDI Out is always a plain, unmodified passthrough — this node
 * never plays its captured pattern back itself (see NodeKind::MidiRecorder's
 * own comment in GraphTypes.h for that scope decision). The pattern shown
 * here is purely a static "freeze" of whatever was captured, reused
 * elsewhere (turned into a PianoRoll node) rather than played by this node.
 *
 * Param id below is Source/Nodes/MidiRecorderProcessor.h's own constexpr id,
 * hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts gotcha).
 * Armed/recording/elapsed/capturedEventCount/overflowed values come from the
 * live store's `midiRecorderStates` channel (bridge.onMidiRecorderStateUpdate,
 * ~30Hz), same self-contained-readout shape RecorderNode.tsx's own
 * `recorderStates` channel establishes. Armed/recording/overflowed are React
 * state; the running counter changes every tick and is drawn into the DOM.
 */
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { devicePx } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, vizColor } from "@/lib/viz/vizStyle";
import { memo, useEffect, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { LiveText } from "@/live/overlay/LiveText";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { LOWEST_PITCH, HIGHEST_PITCH } from "@/nodes/pianoRollShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { formatElapsed } from "@/lib/format";
import type { MidiNoteDescriptor, MidiRecorderTake, PortDescriptor } from "@/types";

const ARM_PARAM_ID = 1;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Same look as every other record surface (lib/RecordArmButton.tsx). The
// param wiring stays local: this node's arm param shares RecorderNode's id
// (ARM_PARAM_ID = 1) purely by coincidence, not by any real coupling.
function ArmRecordButton({ nodeId, armed, recording }: { nodeId: number; armed: boolean; recording: boolean }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const state = recordArmState(armed, recording);

  return (
    <RecordArmButton
      state={state}
      title={armed ? "Disarm" : "Arm for recording"}
      onClick={() => {
        const v = armed ? 0 : 1;
        setParamValueLive(nodeId, ARM_PARAM_ID, v);
        void setParamValue(nodeId, ARM_PARAM_ID, v);
      }}
    >
      {state === "recording" ? "Recording" : state === "armed" ? "Armed" : "Arm"}
    </RecordArmButton>
  );
}

// The running take time and event count, only mounted while recording and
// painted on the live overlay (room for a six digit event count).
function RecorderCounter({ nodeId }: { nodeId: number }) {
  return (
    <LiveText
      className="rec-elapsed"
      kind="midiRecorder.counter"
      sources={[{ channel: "midiRecorderStates", key: nodeId }]}
      text={() => {
        const s = liveStore.get("midiRecorderStates", nodeId);
        return `${formatElapsed(s?.elapsedSeconds ?? 0)} · ${s?.capturedEventCount ?? 0}`;
      }}
      widthEm={8.4}
    />
  );
}

// A read-only, non-interactive compact preview of the captured pattern —
// the same "compact node shows a passive thumbnail, full editing lives in
// the docked panel" precedent AudioLoop's own static waveform thumbnails
// establish (see RecorderNode.tsx's WaveformPanel). Deliberately not
// PianoRollNode.tsx's full interactive click-to-add/remove grid: this
// node's body already has to fit Arm/counter/take-history in one box, and
// notes land here by recording, not by clicking, so a passive preview is
// both cheaper and more honest about how this node is actually used.
function PatternPreview({ notes, patternLengthBeats }: { notes: MidiNoteDescriptor[]; patternLengthBeats: number }) {
  if (notes.length === 0 || patternLengthBeats <= 0) return null;

  const pitchSpan = Math.max(1, HIGHEST_PITCH - LOWEST_PITCH);

  return (
    <div className="midi-recorder-node__pattern-wrap">
      <VizCanvas
        height={VIZ_HEIGHT.preview}
        hoverLabels={false}
        className="midi-recorder-node__pattern-preview"
        deps={[notes, patternLengthBeats]}
        draw={({ ctx, box }) => {
          const noteH = Math.max(2, Math.min(4, box.h / pitchSpan));
          const px = devicePx(ctx);
          ctx.fillStyle = vizColor("midi");
          for (const n of notes) {
            const x = box.x + (n.startBeat / patternLengthBeats) * box.w;
            const w = Math.max(px, (n.lengthBeats / patternLengthBeats) * box.w - px);
            const y = box.y + ((HIGHEST_PITCH - n.pitch) / pitchSpan) * (box.h - noteH);
            ctx.fillRect(x, y, w, noteH);
          }
        }}
      />
    </div>
  );
}

// Take history + per-take export — see ProjectController::
// getMidiRecorderTakeHistory/exportMidiRecorderTake/
// createPianoRollFromMidiRecorderTake.
// Fetches on mount and whenever `recording` transitions true -> false (a
// take just finished), same precedent RecorderNode.tsx's own
// TakeHistoryPanel sets. Renders newest-first but exports using the
// ORIGINAL oldest-first index every time, same reasoning that component's
// own comment gives.
function TakeHistoryPanel({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  const getMidiRecorderTakeHistory = useGraphStore((s) => s.getMidiRecorderTakeHistory);
  const createPianoRollFromMidiRecorderTake = useGraphStore((s) => s.createPianoRollFromMidiRecorderTake);
  const exportMidiRecorderTake = useGraphStore((s) => s.exportMidiRecorderTake);
  const [takes, setTakes] = useState<MidiRecorderTake[]>([]);
  const [busyIndex, setBusyIndex] = useState<number | null>(null);
  const wasRecordingRef = useRef(recording);

  useEffect(() => {
    void getMidiRecorderTakeHistory(nodeId).then(setTakes);
  }, [nodeId, getMidiRecorderTakeHistory]);

  useEffect(() => {
    if (wasRecordingRef.current && !recording) {
      void getMidiRecorderTakeHistory(nodeId).then(setTakes);
    }
    wasRecordingRef.current = recording;
  }, [recording, nodeId, getMidiRecorderTakeHistory]);

  if (takes.length === 0) return null;

  return (
    <div className="take-history">
      {takes
        .map((take, index) => ({ take, index }))
        .reverse()
        .map(({ take, index }) => (
          <div key={index} className="take-history__row">
            <span className="take-history__name" title={`${take.noteCount} notes, ${take.lengthBeats.toFixed(2)} beats`}>
              Take {index + 1} — {take.noteCount} notes
            </span>
            <div className="take-history__actions">
              <button
                type="button"
                title={`Export Take ${index + 1} to a new Piano Roll node`}
                disabled={busyIndex === index}
                onClick={async () => {
                  setBusyIndex(index);
                  try {
                    await createPianoRollFromMidiRecorderTake(nodeId, index);
                  } finally {
                    setBusyIndex(null);
                  }
                }}
                className={chipButtonClass("neutral")}
              >
                To Piano Roll
              </button>
              <button
                type="button"
                title={`Export Take ${index + 1} as a Standard MIDI File`}
                disabled={busyIndex === index}
                onClick={async () => {
                  setBusyIndex(index);
                  try {
                    await exportMidiRecorderTake(nodeId, index);
                  } finally {
                    setBusyIndex(null);
                  }
                }}
                className={chipButtonClass("neutral")}
              >
                Export
              </button>
            </div>
          </div>
        ))}
    </div>
  );
}

function MidiRecorderNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const notes = data.notes ?? [];
  const patternLengthBeats = data.patternLengthBeats ?? 8;

  // Armed, recording and overflowed as three bits, so a tick that changes none
  // of them renders nothing.
  const stateBits = useLiveSelector(
    "midiRecorderStates",
    nodeId,
    (s) => (s?.armed ? 1 : 0) | (s?.recording ? 2 : 0) | (s?.overflowed ? 4 : 0)
  );
  const armed = (stateBits & 1) !== 0;
  const recording = (stateBits & 2) !== 0;
  const overflowed = (stateBits & 4) !== 0;

  return (
    <div
      className={`midi-recorder-node node-box ${
        selected ? "node-box--selected" : recording ? "midi-recorder-node--recording" : ""
      }`}
    >
      <div className="midi-recorder-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Recorder" />
      </div>

      <div className="midi-recorder-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="rec-arm-row">
        <ArmRecordButton nodeId={nodeId} armed={armed} recording={recording} />
        {recording && <RecorderCounter nodeId={nodeId} />}
      </div>

      {overflowed && (
        <div
          className="midi-recorder-node__overflow-banner"
          title="This take's capture buffer filled up — some events were dropped"
        >
          Capture buffer full — some events dropped
        </div>
      )}

      <PatternPreview notes={notes} patternLengthBeats={patternLengthBeats} />

      <TakeHistoryPanel nodeId={nodeId} recording={recording} />
    </div>
  );
}

export const MidiRecorderNode = memo(MidiRecorderNodeImpl);
