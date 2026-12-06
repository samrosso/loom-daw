/**
 * Plugin instance node: GUI button, format badge, macros.
 * Map Parameter's Control port toggle lives on ParamKnob.
 */
import { memo, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { PluginPicker } from "@/nodes/PluginPicker";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { useIsOverview } from "@/OverviewContext";
import { usePluginParamList } from "@/lib/pluginParams";
import type { NodeDescriptor, PortDescriptor } from "@/types";
import { Checkbox } from "@/lib/Checkbox";

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function MapParameterControl({ nodeId, data }: { nodeId: number; data: NodeDescriptor }) {
  const mapParameter = useGraphStore((s) => s.mapParameter);
  const [open, setOpen] = useState(false);
  const list = usePluginParamList(data, open);
  const exposedIds = new Set(data.params.filter((p) => p.exposed).map((p) => p.id));
  const unexposed = (list ?? []).filter(([id]) => !exposedIds.has(id));
  const [selected, setSelected] = useState<number | "">("");
  const effective: number | "" =
    selected !== "" && unexposed.some(([id]) => id === selected) ? selected : (unexposed[0]?.[0] ?? "");

  if ((data.paramCount ?? 0) <= exposedIds.size) return null;

  if (!open)
    return (
      <div className="plugin-device-node__map-row">
        <button type="button" className={chipButtonClass("action", "plugin-device-node__map-button")} onClick={() => setOpen(true)}>
          Map parameter…
        </button>
      </div>
    );

  if (list === undefined) return null;

  return (
    <div className="plugin-device-node__map-row">
      <SearchableSelect
        className="plugin-device-node__map-select"
        options={unexposed.map(([id, name]) => ({ value: id, label: name }))}
        value={effective}
        onChange={setSelected}
        placeholder="Search parameters…"
      />
      <button
        type="button"
        className={chipButtonClass("action", "plugin-device-node__map-button")}
        onClick={() => typeof effective === "number" && void mapParameter(nodeId, effective, true)}
      >
        + Map
      </button>
    </div>
  );
}

// Toggle per secondary input bus, e.g. Sidechain.
// Only the host can enable it.
// A disabled bus has no port, so shows here.
function BusToggleControl({ nodeId, data }: { nodeId: number; data: NodeDescriptor }) {
  const setPluginBusEnabled = useGraphStore((s) => s.setPluginBusEnabled);
  const buses = data.pluginInputBuses ?? [];

  if (buses.length === 0) return null;

  return (
    <div className="plugin-device-node__buses">
      {buses.map((bus) => (
        <label key={bus.busIndex} className="plugin-device-node__bus-row">
          <Checkbox checked={bus.enabled} onChange={(v) => void setPluginBusEnabled(nodeId, bus.busIndex, v)} />
          {bus.name} In
        </label>
      ))}
    </div>
  );
}

function PluginDeviceNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const exposedParams = data.params.filter((p) => p.exposed);

  // Hooks must all run before the empty-state return.
  const isEditorOpen = useGraphStore((s) => s.pluginGuiOpen[nodeId] ?? false);
  const showPluginGui = useGraphStore((s) => s.showPluginGui);
  const hidePluginGui = useGraphStore((s) => s.hidePluginGui);
  const mapParameter = useGraphStore((s) => s.mapParameter);
  const simulatePluginCrash = useGraphStore((s) => s.simulatePluginCrash);
  const restartPlugin = useGraphStore((s) => s.restartPlugin);
  const isRestarting = useGraphStore((s) => s.restarting[nodeId] ?? false);

  // A fresh "Plugin" node has no identifier yet.
  if (!data.pluginIdentifier) {
    return (
      <div className={`plugin-device-node plugin-device-node--empty node-box ${selected ? "node-box--selected" : ""}`}>
        <div className="plugin-device-node__header plugin-device-node__header--empty node-box__header">
          <NodeTitle nodeId={nodeId} name={data.name} fallback="Plugin" />
        </div>
        {/* Choosing rebuilds the node, so hidden here. */}
        {!isOverview && (
          <div className="plugin-device-node__empty-body">
            <PluginPicker nodeId={nodeId} />
          </div>
        )}
      </div>
    );
  }

  return (
    <div
      className={`plugin-device-node node-box ${
        data.crashed ? "plugin-device-node--crashed" : selected ? "node-box--selected" : ""
      }`}
    >
      <div className="plugin-device-node__header node-box__header">
        <div className="plugin-device-node__title-wrap">
          <NodeTitle
            nodeId={nodeId}
            name={data.name}
            fallback={data.pluginName ?? "Plugin"}
            className="plugin-device-node__title"
          />
          {data.pluginVendor && <div className="plugin-device-node__vendor">{data.pluginVendor}</div>}
        </div>
        <span className="plugin-device-node__format-badge">
          {data.pluginFormat ?? "VST3"}
        </span>
        {data.sandboxed && (
          <span
            title="Runs in its own isolated process — see the Load Plugin (Sandboxed) button."
            className="plugin-device-node__sandboxed-badge"
          >
            Sandboxed
          </span>
        )}
        <button
          type="button"
          className={chipButtonClass(isEditorOpen ? "selected" : "neutral", "plugin-device-node__edit-button")}
          onClick={() => void (isEditorOpen ? hidePluginGui(nodeId) : showPluginGui(nodeId))}
        >
          Edit
        </button>
      </div>

      {/* Only sandboxed plugins can report a crash. */}
      {data.sandboxed && data.crashed && (
        <div className="plugin-device-node__crash-banner">
          <span className="plugin-device-node__crash-text">Plugin crashed</span>
          <button
            type="button"
            disabled={isRestarting}
            className={chipButtonClass("danger", "plugin-device-node__restart-button")}
            onClick={() => void restartPlugin(nodeId)}
          >
            {isRestarting ? "Restarting…" : "Restart"}
          </button>
        </div>
      )}
      {data.sandboxed && !data.crashed && (
        <div className="plugin-device-node__simulate-crash-row">
          <button
            type="button"
            title="Debug: kills this node's child process to demonstrate crash isolation."
            className="nodrag ghost-button plugin-device-node__simulate-crash-button"
            onClick={() => void simulatePluginCrash(nodeId)}
          >
            Simulate crash
          </button>
        </div>
      )}

      <div className="plugin-device-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <BusToggleControl nodeId={nodeId} data={data} />

      {exposedParams.length > 0 && (
        <div className="plugin-device-node__params node-box__params">
          {exposedParams.map((p) => (
            <div key={p.id} className="plugin-device-node__param-row param-cell">
              <div className="plugin-device-node__param-knob-wrap">
                <ParamKnob
                  nodeId={nodeId}
                  paramId={p.id}
                  name={p.name}
                  value={p.value}
                  rangeStart={p.rangeStart}
                  rangeEnd={p.rangeEnd}
                  resetValue={p.resetValue}
                  stepped={p.stepped}
                  logarithmic={p.logarithmic}
                  mappedControlPort={p.mappedControlPort}
                  kind={data.kind}
                  exposedToGroup={p.exposedToGroup}
                  canExposeToGroup={data.parentGroupId !== 0}
                />
              </div>
              <button
                type="button"
                title="Remove from macro strip"
                className={chipButtonClass("neutral", "plugin-device-node__param-remove-button")}
                onClick={() => void mapParameter(nodeId, p.id, false)}
              >
                ✕
              </button>
            </div>
          ))}
        </div>
      )}

      <MapParameterControl nodeId={nodeId} data={data} />
    </div>
  );
}

export const PluginDeviceNode = memo(PluginDeviceNodeImpl);
