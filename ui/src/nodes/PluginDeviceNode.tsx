/**
 * Plugin instance node: GUI button, format badge, macros.
 * Map Parameter's Control port toggle lives on ParamKnob.
 * Favorites are sorted first by the backend.
 * So toggling just re-fetches the catalogue.
 */
import { memo, useEffect, useRef, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import * as Popover from "@radix-ui/react-popover";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { useIsOverview } from "@/OverviewContext";
import type { NodeDescriptor, PortDescriptor } from "@/types";
import { Checkbox } from "@/lib/Checkbox";

// "Choose Plugin..." lists scanned plugins, not raw files.
// The portal popover needs no "nodrag" tricks.
function PluginPicker({ nodeId }: { nodeId: number }) {
  const availablePlugins = useGraphStore((s) => s.availablePlugins);
  const scanning = useGraphStore((s) => s.scanning);
  const fetchAvailablePlugins = useGraphStore((s) => s.fetchAvailablePlugins);
  const instantiatePlugin = useGraphStore((s) => s.instantiatePlugin);
  const setPluginFavorite = useGraphStore((s) => s.setPluginFavorite);
  const isLoading = useGraphStore((s) => s.instantiating[nodeId] ?? false);
  const [sandboxed, setSandboxed] = useState(false);
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const triggerRef = useRef<HTMLButtonElement>(null);
  const contentRef = useRef<HTMLDivElement>(null);
  const pressedOutside = useRef(false);

  // Radix waits for a click. The canvas swallows mousedown.
  useEffect(() => {
    if (!open) return;
    pressedOutside.current = false;
    const onPointerDown = (e: PointerEvent) => {
      const target = e.target as Node;
      if (contentRef.current?.contains(target) || triggerRef.current?.contains(target)) return;
      pressedOutside.current = true;
      setOpen(false);
    };
    window.addEventListener("pointerdown", onPointerDown, true);
    return () => window.removeEventListener("pointerdown", onPointerDown, true);
  }, [open]);

  const filteredPlugins = (() => {
    const q = query.trim().toLowerCase();
    if (!q) return availablePlugins;
    return availablePlugins.filter(
      (p) => p.name.toLowerCase().includes(q) || (p.vendor ?? "").toLowerCase().includes(q),
    );
  })();

  return (
    <Popover.Root
      open={open}
      onOpenChange={(next) => {
        setOpen(next);
        setQuery("");
        if (next) void fetchAvailablePlugins();
      }}
    >
      <Popover.Trigger asChild>
        <button
          ref={triggerRef}
          type="button"
          disabled={isLoading}
          className="nodrag plugin-device-node__picker-trigger"
        >
          {isLoading ? "Loading…" : "Choose Plugin…"}
        </button>
      </Popover.Trigger>
      <Popover.Portal>
        <Popover.Content
          ref={contentRef}
          // Refocusing the trigger would steal the outside press's focus.
          onCloseAutoFocus={(e) => pressedOutside.current && e.preventDefault()}
          side="right"
          align="start"
          sideOffset={8}
          className="nodrag plugin-device-node__picker-popover popup-surface"
        >
          <input
            type="text"
            autoFocus
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            placeholder="Search plugins…"
            className="field-input plugin-device-node__picker-search"
          />
          <div className="plugin-device-node__picker-list">
            {availablePlugins.length === 0 && (
              <div className="plugin-device-node__picker-empty">
                {scanning ? "Scanning…" : "No plugins found — add a folder in Settings."}
              </div>
            )}
            {availablePlugins.length > 0 && filteredPlugins.length === 0 && (
              <div className="plugin-device-node__picker-empty">No matches</div>
            )}
            {filteredPlugins.map((p) => (
              <div key={p.id} className="plugin-device-node__picker-row">
                <button
                  type="button"
                  title={p.favorite ? "Remove from favorites" : "Add to favorites"}
                  className={`nodrag plugin-device-node__picker-favorite ${
                    p.favorite ? "plugin-device-node__picker-favorite--active" : "plugin-device-node__picker-favorite--idle"
                  }`}
                  onClick={(e) => {
                    e.stopPropagation();
                    void setPluginFavorite(p.id, !p.favorite);
                  }}
                >
                  {p.favorite ? "★" : "☆"}
                </button>
                <button
                  type="button"
                  className="plugin-device-node__picker-option"
                  onClick={() => {
                    setOpen(false);
                    void instantiatePlugin(nodeId, p.id, sandboxed);
                  }}
                >
                  <span className="plugin-device-node__picker-option-name">{p.name}</span>
                  <span className="plugin-device-node__picker-option-meta">
                    {p.vendor || "Unknown vendor"} · {p.format}
                  </span>
                </button>
              </div>
            ))}
          </div>
          <label
            className="plugin-device-node__picker-sandbox-row"
            title="Runs in its own isolated process — a crash there won't take down the rest of the graph."
          >
            <Checkbox checked={sandboxed} onChange={setSandboxed} />
            Run in isolated process
          </label>
        </Popover.Content>
      </Popover.Portal>
    </Popover.Root>
  );
}

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function MapParameterControl({ nodeId, data }: { nodeId: number; data: NodeDescriptor }) {
  const mapParameter = useGraphStore((s) => s.mapParameter);
  const unexposed = data.params.filter((p) => !p.exposed);
  const [selected, setSelected] = useState<number | "">(unexposed[0]?.id ?? "");

  if (unexposed.length === 0) return null;

  return (
    <div className="plugin-device-node__map-row">
      <SearchableSelect
        className="plugin-device-node__map-select"
        options={unexposed.map((p) => ({ value: p.id, label: p.name }))}
        value={selected}
        onChange={setSelected}
        placeholder="Search parameters…"
      />
      <button
        type="button"
        className={chipButtonClass("neutral", "plugin-device-node__map-button")}
        onClick={() => selected !== "" && void mapParameter(nodeId, selected, true)}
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
