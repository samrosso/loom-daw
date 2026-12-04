/**
 * The Recorder node — bespoke component (not DeviceNode's generic path),
 * for the same reason CompressorNode.tsx is: a live, time-varying readout
 * (armed/recording state, elapsed time, a Peak/RMS meter) needs somewhere
 * to draw that a generic params list can't express, plus two toggle
 * buttons (Arm/Monitor) that read better as dedicated controls than as
 * generic 0/1 knobs — same "own component for a dedicated button, not a
 * knob" precedent MixerNode.tsx's own Mute button already set.
 *
 * Param ids below are Source/Nodes/RecorderProcessor.h's own constexpr
 * ids, hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts
 * gotcha). Armed/recording/elapsed/meter values come from the live store's
 * `recorderStates` channel (bridge.onRecorderStateUpdate, ~30Hz) rather than
 * the params array — see that event's own doc comment in types.ts for why
 * `armed` is duplicated there even though it's also visible as an ordinary
 * param value: this readout is meant to be self-contained.
 *
 * Only armed/recording are React state here (useLiveSelector, so a change
 * re-renders the node). Elapsed time, the level meter and the live waveform
 * change every tick and draw straight into the DOM instead.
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

// The waveform's drawing area: 13rem minus the node's own border and the
// row's padding leaves 190px, minus the shared visualizer frame's 1px
// border on each side.

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Ctrl+click arms with the take starting on the next bar line
// (ProjectController::armRecordAtNextBar); `waitingForBar` is that wait.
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

// Live waveform panel — accumulated by the store's syncRecorderWaveform
// (bridge.getRecorderWaveform), triggered off the same recorder-state-update
// push ArmRecordButton's own readouts use. Stays visible after recording
// stops, frozen on the last take's shape, until the next take's generation
// bump clears it (store.ts's own reset contract) — no extra logic needed
// here. `vizWaveform` folds any bucket count into one column per device
// pixel, so a long take renders as an increasingly dense shape rather than
// scrolling.
function WaveformPanel({ nodeId, recording }: { nodeId: number; recording: boolean }) {
  // Only whether a waveform exists is React state; the path itself is painted
  // on the live overlay over a static canvas while buckets accumulate.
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
  // The canvas only exists once a waveform does, and the colors follow `recording`.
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

// The running take time, only mounted while recording. Painted on the live
// overlay ("100:00" is the longest it reads before the minutes widen).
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
// Take history + per-take export — see ProjectController::
// getRecorderTakeHistory/exportRecorderTake. Fetches on mount and whenever
// `recording` transitions true -> false (a take just finished), rather than
// polling — take history changes only on a successful stop/finalize.
// Renders newest-first (most useful takes read first) but exports using the
// ORIGINAL oldest-first index every time — `.reverse()` below only changes
// render order, `index` always stays tied to getRecorderTakeHistory()'s own
// ordering, which exportRecorderTake resolves against on the native side.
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

  // Armed/recording/waiting-for-bar as bits, so a tick that changes none
  // renders nothing.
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
