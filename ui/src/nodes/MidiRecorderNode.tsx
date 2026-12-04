/**
 * MIDI Recorder node: arm, takes and take preview.
 * No editor: "To Piano Roll" copies a take there.
 * MIDI passes through; the node never plays takes.
 * The running counter draws into the DOM.
 * Param ids are hand-synced with MidiRecorderProcessor.h.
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

// ARM_PARAM_ID matching RecorderNode's is coincidence.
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

// Mounted only while recording, painted on the overlay.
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

// Passive preview: notes arrive by recording, not clicks.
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

// Refetches when a take finishes.
// Shown newest-first, exported by oldest-first index.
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

  // Packed bits, so unchanged ticks render nothing.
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
