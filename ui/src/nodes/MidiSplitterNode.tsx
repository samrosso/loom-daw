/**
 * NodeKind::MidiSplitter: one MIDI In, 2..8 MIDI Outs (see
 * Source/Nodes/MidiSplitterProcessor.h). Mode picks how each note finds its
 * output: Key split, Velocity split, Channel, or Round Robin.
 *
 * Bespoke rather than DeviceNode: outputs are added and removed at runtime,
 * and each output row pairs its own source Handle with the one control the
 * current Mode reads (its Key split, Velocity split or Channel). Outputs
 * are positional: removing one renumbers the rest, and their cables and
 * params follow (GraphModel::removeMidiSplitterOutput). Out 1 always starts
 * at the bottom of the range, so it shows no split control.
 *
 * Key and Velocity splits are passed to ParamKnob under short names so the
 * shared format table matches all eight outputs. Channel is a bare Select.
 */
import { memo } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import { Select, type SelectOption } from "@/lib/Select";
import type { ParamDescriptor, PortDescriptor } from "@/types";

// Mirrors MidiSplitterProcessor.h.
const MODE_PARAM_ID = 1;
const KEY_PARAM_BASE = 100;
const VELOCITY_PARAM_BASE = 200;
const CHANNEL_PARAM_BASE = 300;
const MIN_OUTPUTS = 2;
const MAX_OUTPUTS = 8;

const MODE_KEY = 0;
const MODE_VELOCITY = 1;
const MODE_CHANNEL = 2;

// MidiSplitterProcessor::restChannel is 0.
const CHANNEL_OPTIONS: SelectOption[] = [
  { value: 0, label: "Rest" },
  ...Array.from({ length: 16 }, (_, i) => ({ value: i + 1, label: `Channel ${i + 1}`, short: `Ch ${i + 1}` })),
];

const MODE_HINTS = [
  "Each output takes notes from its key upward",
  "Each output takes notes from its velocity upward",
  "Each output takes its channel; Rest takes the others",
  "Notes take turns across the outputs",
];

function SplitterParam({
  nodeId,
  param,
  shortName,
  canExposeToGroup,
}: {
  nodeId: number;
  param: ParamDescriptor;
  shortName: string;
  canExposeToGroup: boolean;
}) {
  return (
    <ParamKnob
      nodeId={nodeId}
      paramId={param.id}
      name={shortName}
      value={param.value}
      rangeStart={param.rangeStart}
      rangeEnd={param.rangeEnd}
      resetValue={param.resetValue}
      stepped={param.stepped}
      logarithmic={param.logarithmic}
      mappedControlPort={param.mappedControlPort}
      kind="midiSplitter"
      exposedToGroup={param.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
      layout="row"
    />
  );
}

// A bare select rather than ParamKnob's stepped cell: one titled
// "Channel" cell per row repeated the same header eight times.
function ChannelSelect({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  return (
    <Select
      options={CHANNEL_OPTIONS}
      value={Math.round(param.value)}
      onChange={(v) => {
        setParamValueLive(nodeId, param.id, v);
        void setParamValue(nodeId, param.id, v);
      }}
    />
  );
}

function OutputRow({
  nodeId,
  port,
  number,
  mode,
  param,
  canRemove,
  canExposeToGroup,
}: {
  nodeId: number;
  port: PortDescriptor;
  number: number;
  mode: number;
  param: ParamDescriptor | undefined;
  canRemove: boolean;
  canExposeToGroup: boolean;
}) {
  const isOverview = useIsOverview();
  const removeOutput = useGraphStore((s) => s.removeMidiSplitterOutput);
  const isSplitMode = mode === MODE_KEY || mode === MODE_VELOCITY;
  const shortName = mode === MODE_KEY ? "Key" : "Velocity";

  let control: React.ReactNode = null;
  if (isSplitMode && number === 1) control = <span className="midi-splitter-node__note">Lowest</span>;
  else if (param && mode === MODE_CHANNEL) control = <ChannelSelect nodeId={nodeId} param={param} />;
  else if (param) control = <SplitterParam nodeId={nodeId} param={param} shortName={shortName} canExposeToGroup={canExposeToGroup} />;

  return (
    <div className="midi-splitter-node__row node-list__row">
      <span className="midi-splitter-node__label">Out {number}</span>
      <div className="midi-splitter-node__control">{control}</div>
      {/* Overview panel: removing an output is structural, hidden there
          like every self-growing node's remove button. */}
      {!isOverview && (
        <button
          type="button"
          onClick={() => void removeOutput(nodeId, port.id)}
          disabled={!canRemove}
          className={chipButtonClass("neutral")}
          title={canRemove ? "Remove this output and its cables" : `A MIDI Splitter keeps at least ${MIN_OUTPUTS} outputs`}
        >
          ✕
        </button>
      )}
      {!isOverview && (
        <Handle
          id={String(port.id)}
          type="source"
          position={Position.Right}
          data-port-kind="midi"
          className="midi-splitter-node__handle port-handle"
          style={{ "--port-color": PORT_COLORS.midi } as React.CSSProperties}
        />
      )}
    </div>
  );
}

function MidiSplitterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const addOutput = useGraphStore((s) => s.addMidiSplitterOutput);
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const modeParam = byId(MODE_PARAM_ID);
  const mode = Math.round(modeParam?.value ?? 0);
  const base = mode === MODE_KEY ? KEY_PARAM_BASE : mode === MODE_VELOCITY ? VELOCITY_PARAM_BASE : CHANNEL_PARAM_BASE;
  const showsParam = mode === MODE_KEY || mode === MODE_VELOCITY || mode === MODE_CHANNEL;

  const outputs = data.ports
    .filter((p) => p.direction === "out" && p.kind === "midi")
    .sort((a, b) => a.id - b.id);
  // MIDI In plus any "mod" Control In a split param grew.
  const inPorts = data.ports.filter((p) => p.direction === "in");

  return (
    <div className={`midi-splitter-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Splitter" />
      </div>

      <div className="node-box__ports">
        <div>{inPorts.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div />
      </div>

      <div className="node-box__params">
        {modeParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={modeParam.id}
            name="Mode"
            value={modeParam.value}
            rangeStart={modeParam.rangeStart}
            rangeEnd={modeParam.rangeEnd}
            resetValue={modeParam.resetValue}
            stepped={modeParam.stepped}
            logarithmic={modeParam.logarithmic}
            kind="midiSplitter"
            exposedToGroup={modeParam.exposedToGroup}
            canExposeToGroup={canExposeToGroup}
            span="full"
          />
        )}
        <div className="midi-splitter-node__hint">{MODE_HINTS[mode] ?? ""}</div>
      </div>

      <div className="midi-splitter-node__outputs node-list">
        {outputs.map((port) => (
          <OutputRow
            key={port.id}
            nodeId={nodeId}
            port={port}
            number={port.id}
            mode={mode}
            param={showsParam ? byId(base + port.id) : undefined}
            canRemove={outputs.length > MIN_OUTPUTS}
            canExposeToGroup={canExposeToGroup}
          />
        ))}
      </div>

      {!isOverview && (
        <div className="node-box__params">
          <button
            type="button"
            onClick={() => void addOutput(nodeId)}
            disabled={outputs.length >= MAX_OUTPUTS}
            className={ADD_ROW_BUTTON_CLASS}
            title={outputs.length >= MAX_OUTPUTS ? `A MIDI Splitter holds at most ${MAX_OUTPUTS} outputs` : "Add an output"}
          >
            + Add Output{outputs.length >= MAX_OUTPUTS ? ` (${MAX_OUTPUTS} max)` : ""}
          </button>
        </div>
      )}
    </div>
  );
}

export const MidiSplitterNode = memo(MidiSplitterNodeImpl);
