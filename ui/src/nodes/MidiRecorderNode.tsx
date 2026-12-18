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
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { LiveText } from "@/live/overlay/LiveText";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { ArmRecordButton, TakeHistoryPanel } from "@/nodes/recorderShared";
import { formatElapsed } from "@/lib/format";
import { portsByDirection } from "@/lib/ports";
import type { MidiNoteDescriptor, MidiRecorderTake } from "@/types";

const ARM_PARAM_ID = 1;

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

  // Fits the take's pitches, padded to at least an octave.
  let lowest = Infinity;
  let highest = -Infinity;
  for (const n of notes) {
    lowest = Math.min(lowest, n.pitch);
    highest = Math.max(highest, n.pitch);
  }
  const pad = Math.max(0, 12 - (highest - lowest)) / 2;
  const top = highest + pad;
  const pitchSpan = highest - lowest + 2 * pad;

  return (
    <div className="midi-recorder-node__pattern-wrap">
      <VizCanvas
        height={VIZ_HEIGHT.preview}
        hoverLabels={false}
        className="midi-recorder-node__pattern-preview"
        deps={[notes, patternLengthBeats, top, pitchSpan]}
        draw={({ ctx, box }) => {
          const noteH = Math.max(2, Math.min(4, box.h / pitchSpan));
          const px = devicePx(ctx);
          ctx.fillStyle = vizColor("midi");
          for (const n of notes) {
            const x = box.x + (n.startBeat / patternLengthBeats) * box.w;
            const w = Math.max(px, (n.lengthBeats / patternLengthBeats) * box.w - px);
            const y = box.y + ((top - n.pitch) / pitchSpan) * (box.h - noteH);
            ctx.fillRect(x, y, w, noteH);
          }
        }}
      />
    </div>
  );
}

function MidiRecorderTakes({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  const getMidiRecorderTakeHistory = useGraphStore((s) => s.getMidiRecorderTakeHistory);
  const createPianoRollFromMidiRecorderTake = useGraphStore((s) => s.createPianoRollFromMidiRecorderTake);
  const exportMidiRecorderTake = useGraphStore((s) => s.exportMidiRecorderTake);
  return (
    <TakeHistoryPanel<MidiRecorderTake>
      nodeId={nodeId}
      recording={recording}
      fetchTakes={getMidiRecorderTakeHistory}
      name={(take, index) => ({
        text: `Take ${index + 1} — ${take.noteCount} notes`,
        title: `${take.noteCount} notes, ${take.lengthBeats.toFixed(2)} beats`,
      })}
      actions={(_take, index) => [
        {
          label: "To Piano Roll",
          title: `Export Take ${index + 1} to a new Piano Roll node`,
          run: () => createPianoRollFromMidiRecorderTake(nodeId, index),
        },
        {
          label: "Export",
          title: `Export Take ${index + 1} as a Standard MIDI File`,
          run: () => exportMidiRecorderTake(nodeId, index),
        },
      ]}
    />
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
        <ArmRecordButton nodeId={nodeId} armParamId={ARM_PARAM_ID} armed={armed} recording={recording} />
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

      <MidiRecorderTakes nodeId={nodeId} recording={recording} />
    </div>
  );
}

export const MidiRecorderNode = memo(MidiRecorderNodeImpl);
