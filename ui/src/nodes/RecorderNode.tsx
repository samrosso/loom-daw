/**
 * Recorder node: arm, monitor, live readouts.
 * Values come from the recorderStates channel.
 * Only armed/recording are React state.
 * Time, meter and waveform draw into the DOM.
 * Param ids are hand-synced with RecorderProcessor.h.
 */
import { memo, useLayoutEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { LiveText } from "@/live/overlay/LiveText";
import { insideBorder } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, LevelZone, nodeStateChannelSource } from "@/nodes/meterShared";
import { ParamChips, ParamSwitch } from "@/nodes/ParamChips";
import { ArmRecordButton, TakeHistoryPanel } from "@/nodes/recorderShared";
import { formatBytes, formatElapsed } from "@/lib/format";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor, RecorderTake } from "@/types";

const ARM_PARAM_ID = 1;
const MONITOR_PARAM_ID = 2;
const INPUT_GAIN_PARAM_ID = 3;
const BIT_DEPTH_PARAM_ID = 4;

const BIT_DEPTH_OPTIONS = ["16-bit", "24-bit", "32-bit float"].map((label) => ({
  label,
  title: `Record at ${label} — takes effect on the next take, not mid-recording`,
}));

// 13rem minus borders and padding leaves 190px.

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
function RecorderTakes({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  const getRecorderTakeHistory = useGraphStore((s) => s.getRecorderTakeHistory);
  const exportRecorderTake = useGraphStore((s) => s.exportRecorderTake);
  return (
    <TakeHistoryPanel<RecorderTake>
      nodeId={nodeId}
      recording={recording}
      fetchTakes={getRecorderTakeHistory}
      name={(take) => ({ text: take.fileName, title: take.fileName })}
      detail={(take) => <span className="take-history__duration">{formatElapsed(take.durationSeconds)}</span>}
      actions={(take, index) => [
        {
          label: "Export",
          title: `Export ${take.fileName} (${formatBytes(take.sizeBytes)})`,
          run: () => exportRecorderTake(nodeId, index),
        },
      ]}
    />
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
        <ArmRecordButton
          nodeId={nodeId}
          armParamId={ARM_PARAM_ID}
          armed={armed}
          recording={recording}
          waitingForBar={waitingForBar}
          atNextBar
        />
        {recording && <RecorderElapsed nodeId={nodeId} />}
      </div>

      <LevelZone
        knob={
          inputGainParam && (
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
          )
        }
        meter={
          <ChannelDbMeter
            source={nodeStateChannelSource("recorderStates", nodeId)}
            disabledTitle={armed ? undefined : "Arm to record. The level still shows the live input"}
            className="level-zone__meter"
          />
        }
      />

      <WaveformPanel nodeId={nodeId} recording={recording} />

      <RecorderTakes nodeId={nodeId} recording={recording} />

      <div className="recorder-node__footer node-box__params">
        {monitorParam && (
          <ParamSwitch nodeId={nodeId} param={monitorParam} title="Audio Out carries the dry input. Off, it is silent while recording" />
        )}

        {bitDepthParam && <ParamChips nodeId={nodeId} param={bitDepthParam} options={BIT_DEPTH_OPTIONS} look="segment-fill" />}
      </div>
    </div>
  );
}

export const RecorderNode = memo(RecorderNodeImpl);
