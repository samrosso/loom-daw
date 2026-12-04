/**
 * Recorder node: arm, monitor, live readouts.
 * Values come from the recorderStates channel.
 * Only armed/recording are React state.
 * Time, meter and waveform draw into the DOM.
 * Param ids are hand-synced with RecorderProcessor.h.
 */
import { memo, useEffect, useLayoutEffect, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { LiveText } from "@/live/overlay/LiveText";
import { insideBorder } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, nodeStateChannelSource } from "@/nodes/meterShared";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { formatBytes, formatElapsed } from "@/lib/format";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import type { ParamDescriptor, PortDescriptor, RecorderTake } from "@/types";

const ARM_PARAM_ID = 1;
const MONITOR_PARAM_ID = 2;
const INPUT_GAIN_PARAM_ID = 3;
const BIT_DEPTH_PARAM_ID = 4;

const BIT_DEPTH_LABELS = ["16-bit", "24-bit", "32-bit float"];

// 13rem minus borders and padding leaves 190px.

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Ctrl+click arms for the next bar line.
function ArmRecordButton({
  nodeId,
  armed,
  recording,
  waitingForBar,
}: {
  nodeId: number;
  armed: boolean;
  recording: boolean;
  waitingForBar: boolean;
}) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const armRecordAtNextBar = useGraphStore((s) => s.armRecordAtNextBar);

  const state = recordArmState(armed, recording, waitingForBar);
  return (
    <RecordArmButton
      state={state}
      title={
        state === "waiting"
          ? "Waiting for the next bar - click to disarm"
          : armed
            ? "Disarm"
            : "Arm for recording (Ctrl+click: start at the next bar)"
      }
      onClick={(e) => {
        if (!armed && (e.ctrlKey || e.metaKey)) {
          void armRecordAtNextBar(nodeId, ARM_PARAM_ID);
          return;
        }
        const v = armed ? 0 : 1;
        setParamValueLive(nodeId, ARM_PARAM_ID, v);
        void setParamValue(nodeId, ARM_PARAM_ID, v);
      }}
    >
      {state === "recording" ? "Recording" : state === "waiting" ? "Next bar" : state === "armed" ? "Armed" : "Arm"}
    </RecordArmButton>
  );
}

function MonitorButton({ nodeId, monitorParam }: { nodeId: number; monitorParam: ParamDescriptor }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const on = monitorParam.value >= 0.5;

  return (
    <button
      type="button"
      title={on ? "Monitor on — Audio Out carries the dry input" : "Monitor off — Audio Out is silent while recording"}
      onClick={() => {
        const v = on ? 0 : 1;
        setParamValueLive(nodeId, monitorParam.id, v);
        void setParamValue(nodeId, monitorParam.id, v);
      }}
      className={chipButtonClass(on ? "selected" : "neutral")}
    >
      Monitor
    </button>
  );
}

function BitDepthSelector({ nodeId, bitDepthParam }: { nodeId: number; bitDepthParam: ParamDescriptor }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const choice = Math.round(bitDepthParam.value);

  return (
    <div className="recorder-node__bit-depth-row">
      {BIT_DEPTH_LABELS.map((label, i) => (
        <button
          key={label}
          type="button"
          title={`Record at ${label} — takes effect on the next take, not mid-recording`}
          onClick={() => {
            setParamValueLive(nodeId, bitDepthParam.id, i);
            void setParamValue(nodeId, bitDepthParam.id, i);
          }}
          className={chipButtonClass(choice === i ? "selected" : "neutral")}
        >
          {label}
        </button>
      ))}
    </div>
  );
}

// Live waveform, frozen after stop until the next take.
// vizWaveform folds any bucket count into device columns.
function WaveformPanel({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  // Only existence is React state.
  const hasWaveform = useLiveSelector("recorderWaveforms", nodeId, (w) => (w?.minPeaks.length ?? 0) > 0);
  const canvasRef = useRef<HTMLCanvasElement>(null);

  const { invalidate, remeasure } = useLiveSlot({
    kind: "recorder.waveform",
    sources: [{ channel: "recorderWaveforms", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const waveform = liveStore.get("recorderWaveforms", nodeId);
      const box = insideBorder(part);
      if (!waveform || waveform.minPeaks.length === 0 || box.w <= 0) return;
      vizWaveform(ctx, box, waveform.minPeaks, waveform.maxPeaks, { signal: recording ? "record" : "audio" });
    },
    debug: () => liveStore.get("recorderWaveforms", nodeId)?.minPeaks.length ?? 0,
  });
  // Canvas mounts late; colours follow `recording`.
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [hasWaveform, recording, remeasure, invalidate]);

  if (!hasWaveform) return null;

  return (
    <div className="recorder-node__waveform">
      <VizCanvas
        ref={canvasRef}
        height={VIZ_HEIGHT.preview}
        hoverLabels={false}
        deps={[]}
        draw={({ ctx, box }) => vizZeroLine(ctx, box, box.y + box.h / 2)}
      />
    </div>
  );
}

// Running time on the overlay, mounted while recording.
function RecorderElapsed({ nodeId }: { nodeId: number }) {
  return (
    <LiveText
      className="rec-elapsed"
      kind="recorder.elapsed"
      sources={[{ channel: "recorderStates", key: nodeId }]}
      text={() => formatElapsed(liveStore.get("recorderStates", nodeId)?.elapsedSeconds ?? 0)}
      widthEm={3.2}
    />
  );
}
// Take history and export.
// Refetches when a take finishes, no polling.
// Shown newest-first, exported by oldest-first index.
function TakeHistoryPanel({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  const getRecorderTakeHistory = useGraphStore((s) => s.getRecorderTakeHistory);
  const exportRecorderTake = useGraphStore((s) => s.exportRecorderTake);
  const [takes, setTakes] = useState<RecorderTake[]>([]);
  const [exportingIndex, setExportingIndex] = useState<number | null>(null);
  const wasRecordingRef = useRef(recording);

  useEffect(() => {
    void getRecorderTakeHistory(nodeId).then(setTakes);
  }, [nodeId, getRecorderTakeHistory]);

  useEffect(() => {
    if (wasRecordingRef.current && !recording) {
      void getRecorderTakeHistory(nodeId).then(setTakes);
    }
    wasRecordingRef.current = recording;
  }, [recording, nodeId, getRecorderTakeHistory]);

  if (takes.length === 0) return null;

  return (
    <div className="take-history">
      {takes
        .map((take, index) => ({ take, index }))
        .reverse()
        .map(({ take, index }) => (
          <div key={index} className="take-history__row">
            <span className="take-history__name" title={take.fileName}>
              {take.fileName}
            </span>
            <div className="take-history__actions">
              <span className="take-history__duration">{formatElapsed(take.durationSeconds)}</span>
              <button
                type="button"
                title={`Export ${take.fileName} (${formatBytes(take.sizeBytes)})`}
                disabled={exportingIndex === index}
                onClick={async () => {
                  setExportingIndex(index);
                  try {
                    await exportRecorderTake(nodeId, index);
                  } finally {
                    setExportingIndex(null);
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

function RecorderNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  // Packed bits, so unchanged ticks render nothing.
  const stateBits = useLiveSelector(
    "recorderStates",
    nodeId,
    (s) => (s?.armed ? 1 : 0) | (s?.recording ? 2 : 0) | (s?.waitingForBar ? 4 : 0)
  );
  const armed = (stateBits & 1) !== 0;
  const recording = (stateBits & 2) !== 0;
  const waitingForBar = (stateBits & 4) !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const monitorParam = byId(MONITOR_PARAM_ID);
  const inputGainParam = byId(INPUT_GAIN_PARAM_ID);
  const bitDepthParam = byId(BIT_DEPTH_PARAM_ID);

  return (
    <div
      className={`recorder-node node-box ${
        selected ? "node-box--selected" : recording ? "recorder-node--recording" : ""
      }`}
    >
      <div className="recorder-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Recorder" />
      </div>

      <div className="recorder-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="rec-arm-row">
        <ArmRecordButton nodeId={nodeId} armed={armed} recording={recording} waitingForBar={waitingForBar} />
        {recording && <RecorderElapsed nodeId={nodeId} />}
      </div>

      <div className="recorder-node__meter">
        <ChannelDbMeter
          source={nodeStateChannelSource("recorderStates", nodeId)}
          disabledTitle={armed ? undefined : "Arm to record — level still reflects the live input"}
          className="recorder-node__meter-inner"
        />
      </div>

      <WaveformPanel nodeId={nodeId} recording={recording} />

      <TakeHistoryPanel nodeId={nodeId} recording={recording} />

      <div className="recorder-node__footer node-box__params">
        {monitorParam && <MonitorButton nodeId={nodeId} monitorParam={monitorParam} />}

        {inputGainParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={inputGainParam.id}
            name={inputGainParam.name}
            value={inputGainParam.value}
            rangeStart={inputGainParam.rangeStart}
            rangeEnd={inputGainParam.rangeEnd}
            resetValue={inputGainParam.resetValue}
            stepped={inputGainParam.stepped}
            logarithmic={inputGainParam.logarithmic}
            mappedControlPort={inputGainParam.mappedControlPort}
            kind="recorder"
            exposedToGroup={inputGainParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {bitDepthParam && <BitDepthSelector nodeId={nodeId} bitDepthParam={bitDepthParam} />}
      </div>
    </div>
  );
}

export const RecorderNode = memo(RecorderNodeImpl);
