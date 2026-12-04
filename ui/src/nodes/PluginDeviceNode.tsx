/**
 * The plugin "device" node — §6.2. Same idea as DeviceNode.tsx but for
 * NodeKind::PluginInstance: a real GUI behind an Edit button, a format
 * badge, and a macro strip whose membership the user controls (§6.2's "Map
 * parameter" action) rather than one that's fixed at node-creation time the
 * way Gain/Pan/Mixer's always-exposed params are.
 *
 * §6.2's "or, if the user wants it externally modulatable, also creates a
 * Control input port" branch of Map Parameter is implemented — but not
 * here. It lives on ParamKnob itself (DeviceNode.tsx), shared by both this
 * component's macro strip and DeviceNode's own native params, since the
 * toggle only needs a param already on the macro strip (exposedParams
 * below) plus nodeId/paramId — nothing plugin-specific. This component
 * only had to start passing `stepped`/`mappedControlPort` through.
 *
 * Favorites: PluginPicker's own list has a ★/☆ toggle per row
 * (bridge.setPluginFavorite, keyed by catalogue id) — no separate
 * "Favorites" grouping the way the Sampler's picker has (see
 * SamplerNode.tsx), since this list is already flat, not folder-based;
 * getAvailablePlugins() itself sorts favorites first server-side
 * (PluginBridge::handleGetAvailablePlugins), so toggling one just
 * re-fetches the catalogue and lets the new order fall out of that.
 */
import { memo, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import * as Popover from "@radix-ui/react-popover";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { useIsOverview } from "@/OverviewContext";
import type { NodeDescriptor, PortDescriptor } from "@/types";
import { Checkbox } from "@/lib/Checkbox";

// §8, M10 polish: the "Choose Plugin..." control an empty PluginInstance
// node (the palette's "Plugin" entry) shows instead of ports/params/Edit —
// lists the background folder sweep's catalogue (PluginDirectoryScanner)
// rather than a raw file chooser, so the user only ever picks from plugins
// this machine actually has installed and scanned. Radix Popover renders in
// a portal outside this node's own DOM, which conveniently sidesteps
// needing "nodrag" ancestry tricks for anything inside it — a click in the
// portal was never inside React Flow's draggable node wrapper to begin with.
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
          type="button"
          disabled={isLoading}
          className="nodrag plugin-device-node__picker-trigger"
        >
          {isLoading ? "Loading…" : "Choose Plugin…"}
        </button>
      </Popover.Trigger>
      <Popover.Portal>
        <Popover.Content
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

// M11: one row per secondary input bus the plugin declares (e.g.
// "Sidechain") — a checkbox that enables/disables it, since only the host
// can actually route audio into it (see ProjectController::
// setPluginBusEnabled's own comment on why this can't be driven from the
// plugin's own GUI instead). A disabled bus has no PortDescriptor of its
// own yet, so this is the only place its existence is visible until enabled.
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

  // Hooks must run unconditionally on every render of this component
  // instance — the empty-state early return below happens after all of
  // them, even though most only matter once a plugin is actually loaded.
  const isEditorOpen = useGraphStore((s) => s.pluginGuiOpen[nodeId] ?? false);
  const showPluginGui = useGraphStore((s) => s.showPluginGui);
  const hidePluginGui = useGraphStore((s) => s.hidePluginGui);
  const mapParameter = useGraphStore((s) => s.mapParameter);
  const simulatePluginCrash = useGraphStore((s) => s.simulatePluginCrash);
  const restartPlugin = useGraphStore((s) => s.restartPlugin);
  const isRestarting = useGraphStore((s) => s.restarting[nodeId] ?? false);

  // §8, M10 polish: the palette's "Plugin" entry spawns a node with no
  // pluginIdentifier at all — nothing to show ports/params/Edit for yet.
  if (!data.pluginIdentifier) {
    return (
      <div className={`plugin-device-node plugin-device-node--empty node-box ${selected ? "node-box--selected" : ""}`}>
        <div className="plugin-device-node__header plugin-device-node__header--empty node-box__header">
          <NodeTitle nodeId={nodeId} name={data.name} fallback="Plugin" />
        </div>
        {/* Overview panel: choosing a plugin here replaces what this node
            IS and rebuilds its entire port list from scratch — hidden
            outright rather than just its trigger button, since there's
            nothing else in this empty state worth keeping visible without
            it (see the design's own "Plugin picker ... hidden" row). */}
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

      {/* M9, §5.3/§8: "visibly marks that node crashed, and a 'restart
          plugin' action" — the acceptance criterion's own wording. Only
          ever shown for a sandboxed node; an in-process plugin has nothing
          to report here (see ProjectController::hasPluginCrashed). */}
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
