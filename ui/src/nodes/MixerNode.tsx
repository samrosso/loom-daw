/**
 * Mixer node: one channel strip per input.
 * Mute ids are muteParamBase + N, hand-synced.
 * Inputs are added and removed explicitly.
 * Port ids and channels derive from port position.
 * So removing a non-last input renumbers later ones.
 * Level is a dB fader, -60..+3dB.
 * Output Level scales the sum; its meter is post-gain.
 * Input meters apply Level and Mute client-side.
 * The edge tap sits upstream of that gain.
 */
import { memo, useEffect, useRef, useState } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { isParamAutomated } from "@/store/selectors";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, dbToPct, edgeChannelSource } from "@/nodes/meterShared";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { useIsOverview } from "@/OverviewContext";
import { useLiveSelector, useLiveValue } from "@/live/useLive";
import type { ParamDescriptor, PortDescriptor } from "@/types";

// Source/Nodes/MixerProcessor.h's MixerProcessor::muteParamBase.
const MUTE_PARAM_BASE = 100;

// Source/Nodes/MixerProcessor.h's MixerProcessor::recordArmParamBase.
const RECORD_PARAM_BASE = 200;

// Source/Nodes/MixerProcessor.h's MixerProcessor::outputLevelParamId.
const OUTPUT_LEVEL_PARAM_ID = 300;

// Matches MixerProcessor::maxInputs and a fresh Mixer's two.
const MAX_INPUTS = 16;
const MIN_INPUTS = 2;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// A Level's Control port, if "mod" is on.
function portForMappedControl(
  levelParam: ParamDescriptor | undefined,
  portById: (portId: number | undefined) => PortDescriptor | undefined,
): PortDescriptor | undefined {
  return portById(levelParam?.mappedControlPort);
}

// Isolated subscription so meter ticks re-render one strip.
// Used for input meters and the output meter.
function MixerChannelMeter({
  edgeId,
  disabledTitle,
  gainDb,
  muted,
  markerDb,
  liveKeys,
}: {
  edgeId: number | undefined;
  disabledTitle: string;
  // Scales the pre-fader tap by channel gain.
  // Undefined for the output edge, already post-gain.
  gainDb?: number;
  muted?: boolean;
  markerDb?: number;
  // modulatedValues keys, so automation moves the meter too.
  liveKeys?: { level: string; mute: string };
}) {
  const liveDb = useLiveValue("modulatedValues", liveKeys?.level, gainDb);
  const liveMute = useLiveValue("modulatedValues", liveKeys?.mute);
  const isMuted = liveMute === undefined ? muted : liveMute >= 0.5;
  const gain = isMuted ? 0 : liveDb === undefined ? 1 : Math.pow(10, liveDb / 20);

  return (
    <ChannelDbMeter
      className="mixer-node__meter"
      source={edgeChannelSource(edgeId)}
      gain={gain}
      markerDb={markerDb}
      disabledTitle={edgeId === undefined ? disabledTitle : undefined}
    />
  );
}

// Linear in dB. -48 would collide with -60.
const SCALE_MARKS_DB = [-60, -36, -24, -12, 0];

function MixerDbScale() {
  return (
    <div className="mixer-node__scale" aria-hidden="true">
      {SCALE_MARKS_DB.map((db) => (
        <span key={db} className="mixer-node__scale-mark" style={{ left: `${dbToPct(db) * 100}%` }}>
          {db}
        </span>
      ))}
    </div>
  );
}

// Knob beside a viz panel: meter, then dB scale.
function MixerLevelZone({ knob, meter }: { knob: React.ReactNode; meter: React.ReactNode }) {
  return (
    <div className="mixer-node__zone">
      {knob && <div className="mixer-node__knob">{knob}</div>}
      <div className="mixer-node__panel node-box__visualizer">
        {meter}
        <MixerDbScale />
      </div>
    </div>
  );
}

function MixerLevelKnob({
  nodeId,
  param,
  canExposeToGroup,
}: {
  nodeId: number;
  param: ParamDescriptor;
  canExposeToGroup: boolean;
}) {
  return (
    <ParamKnob
      nodeId={nodeId}
      paramId={param.id}
      name="Level"
      format="db"
      value={param.value}
      rangeStart={param.rangeStart}
      rangeEnd={param.rangeEnd}
      resetValue={param.resetValue}
      stepped={param.stepped}
      logarithmic={param.logarithmic}
      mappedControlPort={param.mappedControlPort}
      kind="mixer"
      exposedToGroup={param.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

// Ctrl+click switches on the next bar line.
// The param flips at once; muteWaitingMask lags.
// Any click while waiting cancels the switch.
function MixerMuteButton({ nodeId, muteParam }: { nodeId: number; muteParam: ParamDescriptor }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setMuteAtNextBar = useGraphStore((s) => s.setMuteAtNextBar);
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, muteParam.id, false));
  const bit = 1 << (muteParam.id - MUTE_PARAM_BASE - 1);
  const waiting = useLiveSelector("mixerRecordStates", nodeId, (s) => ((s?.muteWaitingMask ?? 0) & bit) !== 0);
  const liveMute = useLiveValue("modulatedValues", isAutomated ? `${nodeId}:${muteParam.id}` : undefined);
  const muted = (liveMute ?? muteParam.value) >= 0.5;

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>
        <button
          type="button"
          title={
            waiting
              ? muted
                ? "Mutes on the next bar - click to cancel"
                : "Unmutes on the next bar - click to cancel"
              : muted
                ? "Unmute (Ctrl+click: on the next bar)"
                : "Mute (Ctrl+click: on the next bar)"
          }
          onClick={(e) => {
            const v = muted ? 0 : 1;
            if (!waiting && (e.ctrlKey || e.metaKey)) {
              void setMuteAtNextBar(nodeId, muteParam.id, v === 1);
              return;
            }
            setParamValueLive(nodeId, muteParam.id, v);
            void setParamValue(nodeId, muteParam.id, v);
          }}
          className={waiting ? chipButtonClass("neutral", "mute-waiting") : chipButtonClass(muted ? "danger" : "neutral")}
        >
          M
        </button>
      </RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="device-node__context-menu popup-surface popup-menu">
          <RadixContextMenu.Item
            onSelect={() => void useGraphStore.getState().setParamInArrangement(nodeId, muteParam.id, !isAutomated)}
            className="device-node__context-menu-item popup-surface__item"
          >
            {isAutomated ? "Remove Mute from Arrangement" : "Add Mute to Arrangement"}
          </RadixContextMenu.Item>
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}

// Records the raw pre-fader input while armed and playing.
// Ctrl+click arms for the next bar line.
// Recording state comes from backend masks.
function MixerRecordButton({
  nodeId,
  pairIndex,
  recordParam,
}: {
  nodeId: number;
  pairIndex: number;
  recordParam: ParamDescriptor;
}) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const armRecordAtNextBar = useGraphStore((s) => s.armRecordAtNextBar);
  const bit = 1 << (pairIndex - 1);
  const liveBits = useLiveSelector(
    "mixerRecordStates",
    nodeId,
    (s) => (((s?.recordingMask ?? 0) & bit) !== 0 ? 1 : 0) | (((s?.waitingForBarMask ?? 0) & bit) !== 0 ? 2 : 0)
  );
  const armed = recordParam.value >= 0.5;
  const recording = (liveBits & 1) !== 0;
  const waitingForBar = armed && (liveBits & 2) !== 0;

  return (
    <RecordArmButton
      state={recordArmState(armed, recording, waitingForBar)}
      title={
        recording
          ? "Recording - click to stop this channel"
          : waitingForBar
            ? "Waiting for the next bar - click to disarm"
            : armed
              ? "Disarm recording"
              : "Arm for recording (Ctrl+click: start at the next bar)"
      }
      onClick={(e) => {
        if (!armed && (e.ctrlKey || e.metaKey)) {
          void armRecordAtNextBar(nodeId, recordParam.id);
          return;
        }
        const v = armed ? 0 : 1;
        setParamValueLive(nodeId, recordParam.id, v);
        void setParamValue(nodeId, recordParam.id, v);
      }}
      ariaLabel="Record"
    />
  );
}

// Shift+hover previews wire replacement, as in PortRow.
function useShiftHoverToDelete(edgeId: number | undefined) {
  const setPendingDeleteEdge = useGraphStore((s) => s.setPendingDeleteEdge);
  const [isHovering, setIsHovering] = useState(false);

  useEffect(() => {
    if (!isHovering || edgeId === undefined) return;
    function onKeyChange(e: KeyboardEvent) {
      if (e.key !== "Shift") return;
      setPendingDeleteEdge(e.type === "keydown" ? (edgeId ?? null) : null);
    }
    window.addEventListener("keydown", onKeyChange);
    window.addEventListener("keyup", onKeyChange);
    return () => {
      window.removeEventListener("keydown", onKeyChange);
      window.removeEventListener("keyup", onKeyChange);
    };
  }, [isHovering, edgeId, setPendingDeleteEdge]);

  return {
    onPointerEnter: (e: React.PointerEvent) => {
      setIsHovering(true);
      if (e.shiftKey && edgeId !== undefined) setPendingDeleteEdge(edgeId);
    },
    onPointerLeave: () => {
      setIsHovering(false);
      setPendingDeleteEdge(null);
    },
  };
}

// Own component so each row can call hooks.
function MixerInputHeaderRow({
  nodeId,
  port,
  edgeId,
  muteParam,
  recordParam,
  pairIndex,
  canRemove,
}: {
  nodeId: number;
  pairIndex: number;
  port: PortDescriptor;
  edgeId: number | undefined;
  muteParam: ParamDescriptor | undefined;
  recordParam: ParamDescriptor | undefined;
  canRemove: boolean;
}) {
  const isOverview = useIsOverview();
  const hoverHandlers = useShiftHoverToDelete(edgeId);
  const renameMixerInput = useGraphStore((s) => s.renameMixerInput);
  const removeMixerInput = useGraphStore((s) => s.removeMixerInput);

  const [isEditing, setIsEditing] = useState(false);
  const [localName, setLocalName] = useState(port.name);
  const inputRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    if (!isEditing) setLocalName(port.name);
  }, [port.name, isEditing]);

  useEffect(() => {
    if (isEditing) inputRef.current?.select();
  }, [isEditing]);

  function commitName() {
    setIsEditing(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== port.name) void renameMixerInput(nodeId, port.id, trimmed);
    else setLocalName(port.name);
  }

  return (
    <div className="mixer-node__input-header" {...hoverHandlers}>
      {/* Overview has no wires, so no dot. */}
      {!isOverview && (
        <Handle
          id={String(port.id)}
          type="target"
          position={Position.Left}
          data-port-kind="audio"
          className="mixer-node__handle port-handle"
          style={{ "--port-color": PORT_COLORS.audio } as React.CSSProperties}
        />
      )}
      {isEditing ? (
        <input
          ref={inputRef}
          type="text"
          className="nodrag field-input mixer-node__input-name-input"
          value={localName}
          onChange={(e) => setLocalName(e.target.value)}
          onBlur={commitName}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") {
              setLocalName(port.name);
              setIsEditing(false);
            }
          }}
          onPointerDown={(e) => e.stopPropagation()}
        />
      ) : (
        <span
          className="truncate-fill mixer-node__input-name"
          onDoubleClick={(e) => {
            e.stopPropagation();
            setIsEditing(true);
          }}
          title="Double-click to rename this input"
        >
          {port.name}
        </span>
      )}
      {muteParam && <MixerMuteButton nodeId={nodeId} muteParam={muteParam} />}
      {recordParam && <MixerRecordButton nodeId={nodeId} pairIndex={pairIndex} recordParam={recordParam} />}
      {/* Structural, so hidden in the Overview.
          The Handle stays; it is inert there. */}
      {!isOverview && (
        <button
          type="button"
          onClick={() => void removeMixerInput(nodeId, port.id)}
          disabled={!canRemove}
          className={chipButtonClass("neutral")}
          title={canRemove ? "Remove this input" : `A Mixer always keeps at least ${MIN_INPUTS} inputs`}
        >
          ✕
        </button>
      )}
    </div>
  );
}

function MixerNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  // Audio inputs only. Control mod ports also face "in".
  // They render separately, or Handles misalign.
  const inputs = portsByDirection(data.ports, "in").filter((p) => p.kind === "audio");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const portById = (portId: number | undefined): PortDescriptor | undefined =>
    portId === undefined ? undefined : data.ports.find((p) => p.id === portId);

  // Changes only on rewiring, not meter ticks.
  const edges = useGraphStore((s) => s.edges);
  const edgeIdForInput = (portId: number): number | undefined => {
    const edge = edges.find((e) => e.target === String(nodeId) && e.targetHandle === String(portId));
    return edge === undefined ? undefined : Number(edge.id);
  };
  const edgeIdForOutput = (portId: number): number | undefined => {
    const edge = edges.find((e) => e.source === String(nodeId) && e.sourceHandle === String(portId));
    return edge === undefined ? undefined : Number(edge.id);
  };

  const addMixerInput = useGraphStore((s) => s.addMixerInput);
  const canRemoveInput = inputs.length > MIN_INPUTS;

  const outputPort = outputs[0];
  const outputEdgeId = outputPort ? edgeIdForOutput(outputPort.id) : undefined;
  const outputParam = byId(OUTPUT_LEVEL_PARAM_ID);
  const outputModPort = portForMappedControl(outputParam, portById);
  const canExpose = data.parentGroupId !== 0;

  return (
    <div className={`mixer-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="mixer-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Mixer" />
        <span className="mixer-node__input-count">
          {inputs.length}/{MAX_INPUTS}
        </span>
      </div>

      <div className="mixer-node__inputs node-list">
        {inputs.map((port, i) => {
          const pairIndex = i + 1;
          const levelParam = byId(pairIndex);
          const muteParam = byId(MUTE_PARAM_BASE + pairIndex);
          const recordParam = byId(RECORD_PARAM_BASE + pairIndex);
          const modPort = portForMappedControl(levelParam, portById);
          const edgeId = edgeIdForInput(port.id);

          return (
            <div key={port.id} className="mixer-node__input-row">
              <MixerInputHeaderRow
                nodeId={nodeId}
                port={port}
                edgeId={edgeId}
                muteParam={muteParam}
                recordParam={recordParam}
                pairIndex={pairIndex}
                canRemove={canRemoveInput}
              />
              {/* The mod port sits under its audio input. */}
              {modPort && <PortRow port={modPort} id={String(modPort.id)} />}

              <MixerLevelZone
                knob={levelParam && <MixerLevelKnob nodeId={nodeId} param={levelParam} canExposeToGroup={canExpose} />}
                meter={
                  <MixerChannelMeter
                    edgeId={edgeId}
                    disabledTitle="No input connected"
                    gainDb={levelParam?.value}
                    muted={muteParam !== undefined && muteParam.value >= 0.5}
                    markerDb={levelParam?.value}
                    liveKeys={{ level: `${nodeId}:${pairIndex}`, mute: `${nodeId}:${MUTE_PARAM_BASE + pairIndex}` }}
                  />
                }
              />
            </div>
          );
        })}
        {/* Structural, so hidden in the Overview. */}
        {!isOverview && (
          <button
            type="button"
            onClick={() => void addMixerInput(nodeId)}
            disabled={inputs.length >= MAX_INPUTS}
            className={ADD_ROW_BUTTON_CLASS}
            title={inputs.length >= MAX_INPUTS ? `A Mixer holds at most ${MAX_INPUTS} inputs` : "Add another input"}
          >
            + Add Input{inputs.length >= MAX_INPUTS ? ` (${MAX_INPUTS} max)` : ""}
          </button>
        )}
      </div>

      <div className="mixer-node__output">
        <div className="mixer-node__input-header">
          <span className="truncate-fill mixer-node__output-title">Output</span>
          {outputPort && (
            <>
              <span className="mixer-node__output-port">{outputPort.name}</span>
              {!isOverview && (
                <Handle
                  id={String(outputPort.id)}
                  type="source"
                  position={Position.Right}
                  data-port-kind="audio"
                  className="mixer-node__handle port-handle"
                  style={{ "--port-color": PORT_COLORS.audio } as React.CSSProperties}
                />
              )}
            </>
          )}
        </div>
        {outputModPort && <PortRow port={outputModPort} id={String(outputModPort.id)} />}
        <MixerLevelZone
          knob={outputParam && <MixerLevelKnob nodeId={nodeId} param={outputParam} canExposeToGroup={canExpose} />}
          meter={<MixerChannelMeter edgeId={outputEdgeId} disabledTitle="Not connected" markerDb={outputParam?.value} />}
        />
      </div>
    </div>
  );
}

export const MixerNode = memo(MixerNodeImpl);
