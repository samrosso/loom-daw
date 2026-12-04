/**
 * The Mixer node — bespoke component (not DeviceNode's generic path) so
 * each input's Level knob can sit directly under its own port row, right
 * next to a live dB meter and a Mute button, instead of every port living
 * in one column and every Level knob living in a totally separate list
 * below (DeviceNode.tsx's generic layout) — a real per-channel strip reads
 * far better than that once a mixer has more than two or three inputs.
 * Level itself is unchanged: still the same ParamKnob DeviceNode used to
 * render (mod/grp buttons, log-scale heuristic, double-click reset all
 * still work) — only its position moved. Mute is new.
 *
 * Mute param ids are Source/Nodes/MixerProcessor.h's own
 * `muteParamBase + N` (N = the 1-based input pair index, matching Level's
 * own `N` id exactly), hand-synced here — no shared schema, see AGENTS.md's
 * ui/src/types.ts gotcha. Deliberately `exposed: false` on the backend
 * descriptor (ProjectController::buildDescriptor / GraphModel::
 * addMixerInput) and rendered as a plain button here, not through
 * ParamKnob's boolean-checkbox branch: unlike Level, Mute is a brand new
 * control with no prior "mod"/"grp" capability to preserve, and a compact
 * per-channel "M" button is what every real mixer's mute control looks
 * like, not a labeled checkbox.
 *
 * Explicit +/- input buttons pass: the input count is no longer self-growing
 * — a "+ Add Input" button below the input rows and a per-row "✕" (capped
 * at MAX_INPUTS/floored at MIN_INPUTS), the same shape MidiSwitchNode.tsx's/
 * MacroNode.tsx's own "+ Add.../✕" already established — connecting into
 * the last free input no longer mints a new one as a side effect
 * (GraphModel::addMixerInput/removeMixerInput). Unlike MidiSwitch's own
 * removal (which only renumbers display names, ids stay put), a Mixer
 * input's audio port id/Level id/Mute id and its live channel pair are all
 * derived from cumulative port-array POSITION, not from the port's own id
 * (see GraphModel.cpp's audioChannelRangeForPort) — so removing a non-last
 * input fully renumbers every input after it; see GraphModel::
 * removeMixerInput's own doc comment for the full mechanism.
 *
 * dB fader / rename / bigger-meters pass: four more things landed together.
 * (1) Level is a real dB fader now (MixerProcessor::minLevelDb/maxLevelDb,
 * -60..+3dB, 0dB/unity default) instead of a raw 0..1 linear gain — the
 * knob's readout shows dB (lib/paramFormat.ts matches every "Level N"
 * param) so the number reads unambiguously.
 * (2) Any input's own label is renameable in place — double-click it
 * (MixerInputHeaderRow below), the same local-state-then-commit-on-blur/
 * Enter/Escape gesture MacroNode.tsx's own knob/node rename already
 * established — backed by a new `renameMixerInput` bridge call
 * (ProjectController::renameMixerInput) that only touches the port's own
 * name, not the paired Level/Mute params' names. (3) A real bug fixed:
 * a Level knob's own "mod" Control port (rendered via the shared PortRow)
 * used to be nested inside this row's OWN `px-2` padded wrapper, which sat
 * inside the per-input container — two layers of horizontal padding
 * stacking, so that Handle drew ~8px+ inset from the node's true left
 * border instead of flush with it like every other Handle on this node.
 * Fixed by rendering it as a direct sibling of the padded Level-knob
 * wrapper instead of nested inside it, the same single-padding-layer shape
 * MixerInputHeaderRow's own Handle already uses. (4) Per-channel meters
 * moved off the old compact CompactDbMeter (a thin 7px-wide bar sharing
 * its row with the port name) onto a new, bigger, full-width
 * `ChannelDbMeter` (nodes/meterShared.tsx) — its own dedicated row per
 * input, with in-track -12/-6/-3/0dB gradation lines, RMS and Peak drawn as
 * two overlapping color fills in the same track, and a red clip LED that
 * lights whenever the held peak crosses 0dBFS — a plain, reusable
 * component, not Mixer-specific, see that file's own comment. The Mixer's
 * own summed OUTPUT now gets one too (reading off whatever edge its output
 * port feeds, the same edge-tap-lookup precedent every meter here already
 * uses) — previously only the per-input signals were metered at all, not
 * what the node actually sends onward.
 *
 * Buttons esthetic pass: Mute/remove-input/mod/grp/uni-bi all render
 * through ui/src/lib/buttonStyles.ts's shared `chipButtonClass` now (same
 * padding/border-width/text-size for all of them, differing only by color
 * variant), and "+ Add Input" renders through that same file's
 * `ADD_ROW_BUTTON_CLASS`, matching MidiSwitchNode.tsx's/MacroNode.tsx's own
 * add-row buttons and GroupIONode.tsx's original "+ Add Port" — see that
 * file's own top comment for why these are two distinct button families.
 *
 * Post-gain input meters pass: an input's meter used to read the edge tap
 * completely unscaled by that input's own Level/Mute — LevelTapProcessor
 * sits on the incoming wire, upstream of MixerProcessor::processBlock's own
 * per-channel gain multiply, so the meter showed what arrived on the cable,
 * not what the channel was actually contributing to the mix. Since Level's
 * gain is a plain scalar amplitude multiply, peak/RMS both scale by it
 * exactly (`post = pre * gain`) with no need for a second, Mixer-side
 * metering tap — MixerChannelMeter now takes the channel's own Level dB
 * value and Mute state and applies that scaling client-side before handing
 * the result to ChannelDbMeter. The node's own OUTPUT meter is unaffected
 * (still unscaled): it already taps the edge AFTER the sum, which is
 * already fully post-gain for every input at once.
 */
import { memo, useEffect, useRef, useState } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, edgeChannelSource } from "@/nodes/meterShared";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { useIsOverview } from "@/OverviewContext";
import { useLiveSelector } from "@/live/useLive";
import type { ParamDescriptor, PortDescriptor } from "@/types";

// Source/Nodes/MixerProcessor.h's MixerProcessor::muteParamBase.
const MUTE_PARAM_BASE = 100;

// Source/Nodes/MixerProcessor.h's MixerProcessor::recordArmParamBase.
const RECORD_PARAM_BASE = 200;

// Source/Nodes/MixerProcessor.h's MixerProcessor::maxInputs; the floor
// matches the two input pairs ProjectController::buildDescriptor always
// creates for a fresh Mixer node, the same MIN_INPUTS-equals-initial-count
// precedent midiSwitchShared.ts's own MIN_INPUTS already established.
const MAX_INPUTS = 16;
const MIN_INPUTS = 2;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// A Level param's own modulation-input port, if the knob's "mod" toggle has
// been switched on for it (ParamDescriptor::mappedControlPort) — looked up
// by id against the node's full port list, not the audio-only `inputs`
// array above, since this port is PortKind::Control, not Audio.
function portForMappedControl(
  levelParam: ParamDescriptor | undefined,
  portById: (portId: number | undefined) => PortDescriptor | undefined,
): PortDescriptor | undefined {
  return portById(levelParam?.mappedControlPort);
}

// Isolated subscription (same trick LevelEdge.tsx already uses for its own
// edge id) so the ~30Hz meter-update tick only re-renders this one strip,
// not the whole node. Direction-agnostic — driven purely by an edge id, so
// the same component backs both an input row's meter and the node's own
// output meter below (the edge just feeds a different direction). Reads
// straight off the edge (GraphModel::getEdgeLevel/getEdgeRmsLevel via
// LevelTapProcessor), the same live peak/RMS levels LevelEdge.tsx's own
// glow and this file's other meter already read, rather than adding a
// second, Mixer-specific metering path on the backend.
function MixerChannelMeter({
  edgeId,
  disabledTitle,
  gainDb,
  muted,
}: {
  edgeId: number | undefined;
  disabledTitle: string;
  // Post-gain scaling pass: the edge tap sits upstream of MixerProcessor's
  // own per-channel Level gain, so the raw edge peak/RMS is pre-fader —
  // when a channel's own Level (dB) and Mute state are supplied, the raw
  // reading is scaled by that channel's actual linear gain (0 while muted)
  // before it reaches ChannelDbMeter, so the meter shows what this input is
  // really contributing to the mix rather than what arrived on the wire.
  // Left undefined for the node's own output meter, whose edge is already
  // post-sum/post-gain for every input at once — nothing left to apply.
  gainDb?: number;
  muted?: boolean;
}) {
  const gain = muted ? 0 : gainDb === undefined ? 1 : Math.pow(10, gainDb / 20);

  return (
    <ChannelDbMeter
      source={edgeChannelSource(edgeId)}
      gain={gain}
      disabledTitle={edgeId === undefined ? disabledTitle : undefined}
    />
  );
}

// No local/optimistic state needed (unlike ParamKnob's knobs) — a click is
// a single discrete toggle, not a drag gesture, and `muteParam.value` comes
// straight from the store's server-authoritative param list, same "no
// local state" precedent DeviceNode.tsx's GroupExposeButton already uses
// for its own plain click-toggle.
// Ctrl+click switches on the next bar line instead
// (ProjectController::setMuteAtNextBar). The param flips at once; the
// backend's muteWaitingMask says the audio has not followed yet, drawn as
// an outlined red chip. Any click while waiting flips the param back, which
// cancels the switch.
function MixerMuteButton({ nodeId, muteParam }: { nodeId: number; muteParam: ParamDescriptor }) {
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setMuteAtNextBar = useGraphStore((s) => s.setMuteAtNextBar);
  const bit = 1 << (muteParam.id - MUTE_PARAM_BASE - 1);
  const waiting = useLiveSelector("mixerRecordStates", nodeId, (s) => ((s?.muteWaitingMask ?? 0) & bit) !== 0);
  const muted = muteParam.value >= 0.5;

  return (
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
  );
}

// Per-channel record arm, same click-toggle shape as MixerMuteButton. The
// channel records its raw (pre-fader) input to the recordings folder while
// armed and transport plays; several can be armed for a multitrack take.
// Ctrl+click arms with the take starting on the next bar line
// (ProjectController::armRecordAtNextBar). Recording/waiting come from the
// backend's per-channel masks (mixerRecordStates), not from armed+playing.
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

// Shift+hover-to-delete preview — same "hovering an occupied input previews
// the wire a hot-swap drop would replace" behavior DeviceNode.tsx's own
// PortRow establishes (see its comment for the full rationale), reimplemented
// here since Mixer's input rows are bespoke rather than PortRow instances.
// Returns the pointer handlers a bespoke input row's container should spread
// onto itself; `edgeId` is already known by the caller (edgeIdForPort below),
// unlike PortRow which has to look it up itself from node/port ids.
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

// The header row for one Mixer input — port Handle, an inline-renameable
// label (double-click, same local-state-then-commit pattern MacroNode.tsx's
// own knob/node rename already established), Mute, and remove ✕. Its own
// component (not inlined into MixerNodeImpl's .map() below) purely so its
// hooks (rename's local state, useShiftHoverToDelete) have somewhere valid
// to be called once per row.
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
      {/* Overview panel: no wires exist there, so a connector dot is dead
          UI pointing at nothing — same reason DeviceNode's shared PortRow
          drops out entirely. The channel header itself stays: it carries
          the rename field and the strip's own meter. */}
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
      {/* Overview panel: removes an actual audio input port (and its
          paired Level/Mute params) — structural, hidden here for the same
          "add/remove" reason every self-growing-port node in this app
          suppresses it. The Handle just above stays put deliberately —
          unlike MidiSwitch/AudioSwitch's own switch-input rows it isn't
          called out in the design's suppression table, and with
          nodesConnectable off in the Overview it's already inert, just
          not hidden — see OverviewCanvas.tsx's own top comment. */}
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
  // Audio input pairs only — a Level knob's own modulation-input port
  // (PortKind::Control, minted on the fly by ParamKnob's "mod" toggle, see
  // GraphModel::setControlTarget) also lands in `data.ports` with
  // direction "in", but it isn't a mixer channel and must never be handed
  // to MixerInputHeaderRow, which unconditionally draws an audio-colored
  // Handle. It's rendered separately below, right under its channel's
  // audio input header (portForMappedControl) — see this file's own top comment for why
  // that sibling placement (not nested under an extra padded wrapper)
  // matters for Handle alignment.
  const inputs = portsByDirection(data.ports, "in").filter((p) => p.kind === "audio");
  const outputs = portsByDirection(data.ports, "out");

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const portById = (portId: number | undefined): PortDescriptor | undefined =>
    portId === undefined ? undefined : data.ports.find((p) => p.id === portId);

  // Topology-level lookup (which edge, if any, feeds/receives a given
  // port) — changes only when the graph is rewired, not at meter-update
  // rate, so this re-derives from the store's edge list in the render body
  // rather than a selector, same precedent DeviceNode.tsx's ParamKnob
  // already established for its own modulationEdges lookup.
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
              {/* The Level mod port sits right under its channel's audio
                  input, so the channel's two ports read as one group. */}
              {modPort && <PortRow port={modPort} id={String(modPort.id)} />}

              {/* One line per channel: the Level knob in row form, the
                  channel's post-fader meter beside it. */}
              {levelParam ? (
                <div className="node-list__inset">
                  <ParamKnob
                    layout="row"
                    trail={
                      <MixerChannelMeter
                        edgeId={edgeId}
                        disabledTitle="No input connected"
                        gainDb={levelParam.value}
                        muted={muteParam !== undefined && muteParam.value >= 0.5}
                      />
                    }
                    nodeId={nodeId}
                    paramId={levelParam.id}
                    name="Level"
                    value={levelParam.value}
                    rangeStart={levelParam.rangeStart}
                    rangeEnd={levelParam.rangeEnd}
                    resetValue={levelParam.resetValue}
                    stepped={levelParam.stepped}
                    logarithmic={levelParam.logarithmic}
                    mappedControlPort={levelParam.mappedControlPort}
                    kind="mixer"
                    exposedToGroup={levelParam.exposedToGroup}
                    canExposeToGroup={data.parentGroupId !== 0}
                  />
                </div>
              ) : (
                <div className="node-list__inset">
                  <MixerChannelMeter edgeId={edgeId} disabledTitle="No input connected" />
                </div>
              )}
            </div>
          );
        })}
        {/* Overview panel: mints an actual new audio input port — hidden
            for the same "structural" reason the per-row remove button
            above is. */}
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
        {outputs.map((p) => (
          <PortRow key={p.id} port={p} id={String(p.id)} />
        ))}
        <div className="node-list__inset">
          <ParamGroup title="Output">
            <MixerChannelMeter edgeId={outputEdgeId} disabledTitle="Not connected" />
          </ParamGroup>
        </div>
      </div>
    </div>
  );
}

export const MixerNode = memo(MixerNodeImpl);
