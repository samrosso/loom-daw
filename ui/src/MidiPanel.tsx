/**
 * Dock tab listing MIDI mappings.
 * Continuous targets get a depth knob.
 * Stepped targets get takeover, "Rel" and "Mom".
 * The backend blocks colliding captures. This panel says why.
 * Device selection stays in Settings > MIDI.
 */
import { useEffect, useMemo, useState } from "react";
import { useGraphStore, useNodesIgnoringPosition } from "@/store";
import { LABELS } from "@/Palette";
import { MidiMappingAmountRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DockHeader } from "@/dock/dockSlots";
import { SWITCH_STOP_PORT_ID } from "@/nodes/midiSwitchShared";
import type { MidiMapping, MidiMappingMessageType, MidiMappingTargetKind, MidiTakeoverMode, NodeKind } from "@/types";
import { Select } from "@/lib/Select";
import { usePluginParamLists } from "@/lib/pluginParams";

const MESSAGE_TYPE_LABELS: Record<MidiMappingMessageType, string> = {
  controllerChange: "CC",
  noteOn: "Note On",
  noteOff: "Note Off",
  pitchBend: "Pitch Bend",
};

const TAKEOVER_MODE_LABELS: Record<MidiTakeoverMode, string> = {
  jump: "Jump",
  pickup: "Pickup",
  scale: "Scale",
};

// Takeover controls for stepped targets.
// `relative` and `momentary` hide the mode selector.
// "Rel" is CC only, "Mom" note only.
function MidiTakeoverControls({
  mappingId,
  relative,
  momentary,
  takeoverMode,
  isCc,
  isNote,
}: {
  mappingId: number;
  relative: boolean;
  momentary: boolean;
  takeoverMode: MidiTakeoverMode;
  isCc: boolean;
  isNote: boolean;
}) {
  const setMidiMappingTakeoverMode = useGraphStore((s) => s.setMidiMappingTakeoverMode);
  const setMidiMappingRelative = useGraphStore((s) => s.setMidiMappingRelative);
  const setMidiMappingMomentary = useGraphStore((s) => s.setMidiMappingMomentary);

  return (
    <div className="midi-panel__takeover">
      {!relative && !momentary && (
        <Select<MidiTakeoverMode>
          value={takeoverMode}
          options={(Object.keys(TAKEOVER_MODE_LABELS) as MidiTakeoverMode[]).map((mode) => ({
            value: mode,
            label: TAKEOVER_MODE_LABELS[mode],
          }))}
          onChange={(mode) => void setMidiMappingTakeoverMode(mappingId, mode)}
          className="select--compact midi-panel__takeover-select"
        />
      )}
      {isCc && (
        <button
          type="button"
          onClick={() => void setMidiMappingRelative(mappingId, !relative)}
          title="Relative encoder — sends +/- deltas, not an absolute position"
          className={chipButtonClass(relative ? "selected" : "neutral", "midi-panel__takeover-toggle")}
        >
          Rel
        </button>
      )}
      {isNote && (
        <button
          type="button"
          onClick={() => void setMidiMappingMomentary(mappingId, !momentary)}
          title="Momentary — active only while the pad/button is held, off on release"
          className={chipButtonClass(momentary ? "selected" : "neutral", "midi-panel__takeover-toggle")}
        >
          Mom
        </button>
      )}
    </div>
  );
}

// Falls back to raw kind for non-palette kinds.
function nodeKindLabel(kind: NodeKind): string {
  return (LABELS as Record<string, string>)[kind] ?? kind;
}

export function MidiPane() {
  const mappings = useGraphStore((s) => s.midiMappings);
  const fetchMidiMappings = useGraphStore((s) => s.fetchMidiMappings);
  const nodes = useNodesIgnoringPosition();
  const midiLearnState = useGraphStore((s) => s.midiLearnState);
  const startMidiLearn = useGraphStore((s) => s.startMidiLearn);
  const startMidiRelearn = useGraphStore((s) => s.startMidiRelearn);
  const cancelMidiLearn = useGraphStore((s) => s.cancelMidiLearn);
  const removeMidiMapping = useGraphStore((s) => s.removeMidiMapping);

  const [pickerOpen, setPickerOpen] = useState(false);

  useEffect(() => {
    void fetchMidiMappings();
  }, [fetchMidiMappings]);

  // Every param flattened into one searchable list.
  const pluginParams = usePluginParamLists(useMemo(() => nodes.map((n) => n.data), [nodes]));
  const targetOptions = useMemo(
    () =>
      nodes.flatMap((n) => {
        const nodeLabel = n.data.name?.trim() || nodeKindLabel(n.data.kind);
        const rows: readonly (readonly [number, string])[] =
          pluginParams.get(n.data.id) ?? n.data.params.map((p) => [p.id, p.name] as const);
        return rows.map(([id, name]) => ({ value: `${n.data.id}:${id}`, label: `${nodeLabel} — ${name}` }));
      }),
    [nodes, pluginParams]
  );

  function targetLabel(nodeId: number, paramId: number): string {
    const node = nodes.find((n) => n.data.id === nodeId);
    if (!node) return "(deleted)";
    const name =
      node.data.params.find((p) => p.id === paramId)?.name ??
      pluginParams.get(nodeId)?.find(([id]) => id === paramId)?.[1];
    return `${node.data.name?.trim() || nodeKindLabel(node.data.kind)} — ${name ?? "?"}`;
  }

  // Port label, for switchInput and buttonMacro targets.
  function portTargetLabel(nodeId: number, portId: number): string {
    const node = nodes.find((n) => n.data.id === nodeId);
    if (!node) return "(deleted)";
    const port = node.data.ports.find((p) => p.id === portId);
    // A Clips Stop row is a pseudo-port, never listed.
    const portName = portId === SWITCH_STOP_PORT_ID ? "Stop" : (port?.name ?? "?");
    return `${node.data.name?.trim() || nodeKindLabel(node.data.kind)} — ${portName}`;
  }

  function padTargetLabel(nodeId: number, pad: number): string {
    const node = nodes.find((n) => n.data.id === nodeId);
    if (!node) return "(deleted)";
    const padName = node.data.drumPads?.[pad]?.name ?? `Pad ${pad + 1}`;
    return `${node.data.name?.trim() || nodeKindLabel(node.data.kind)} — ${padName}`;
  }

  // Picks by targetKind. All displays go through this.
  function kindTargetLabel(kind: MidiMappingTargetKind | undefined, nodeId: number, paramId: number, portId: number): string {
    if (kind === "drumPad") return padTargetLabel(nodeId, portId);
    if (kind === "switchInput" || kind === "buttonMacro") return portTargetLabel(nodeId, portId);
    return targetLabel(nodeId, paramId);
  }

  function mappingTargetLabel(m: MidiMapping): string {
    return kindTargetLabel(m.targetKind, m.targetNodeId, m.targetParamId, m.targetPortId);
  }

  // Orphans count as stepped: no route, no knob.
  function isStepped(nodeId: number, paramId: number): boolean {
    const node = nodes.find((n) => n.data.id === nodeId);
    const param = node?.data.params.find((p) => p.id === paramId);
    if (param === undefined && node?.data.paramCount !== undefined) return false;
    return param?.stepped ?? true;
  }

  const listeningForNew = midiLearnState.active && !midiLearnState.relearnMappingId;

  // The backend clears this when the next learn starts.
  const conflictMapping = midiLearnState.conflictMappingId
    ? mappings.find((m) => m.id === midiLearnState.conflictMappingId)
    : undefined;

  return (
    <div className="midi-panel">
      <DockHeader
        meta={<span>{mappings.length} {mappings.length === 1 ? "mapping" : "mappings"}</span>}
        tools={
          !pickerOpen ? (
            <button
              type="button"
              onClick={() => setPickerOpen(true)}
              className={chipButtonClass("action")}
              title="Pick a param, then move a control on your MIDI device"
            >
              + Learn
            </button>
          ) : (
            <div className="midi-panel__picker">
              <SearchableSelect
                className="midi-panel__target-picker"
                value=""
                placeholder="Pick a param to map…"
                autoFocus
                onEscape={() => setPickerOpen(false)}
                options={targetOptions}
                onChange={(v) => {
                  const [nodeId, paramId] = v.split(":").map(Number);
                  void startMidiLearn(nodeId, paramId);
                  setPickerOpen(false);
                }}
              />
              <button type="button" onClick={() => setPickerOpen(false)} className={chipButtonClass("action")}>
                Cancel
              </button>
            </div>
          )
        }
      />

      <div className="midi-panel__body">
        {(listeningForNew || (!midiLearnState.active && midiLearnState.conflictMappingId != null)) && (
          <div className="dock-subbar midi-panel__status">
            {listeningForNew && (
              <div className="midi-panel__listening">
                <span className="midi-panel__pulse-dot" />
                Listening for input targeting{" "}
                {kindTargetLabel(
                  midiLearnState.targetKind,
                  midiLearnState.targetNodeId ?? 0,
                  midiLearnState.targetParamId ?? 0,
                  midiLearnState.targetPortId ?? 0
                )}
                …
                <button type="button" onClick={() => void cancelMidiLearn()} className={chipButtonClass("action")}>
                  Cancel
                </button>
              </div>
            )}

            {!midiLearnState.active && midiLearnState.conflictMappingId != null && (
              <div className="midi-panel__conflict">
                Learn blocked — that control is already mapped
                {conflictMapping ? ` to ${mappingTargetLabel(conflictMapping)}` : ""}.
                Remove or relearn it first.
              </div>
            )}
          </div>
        )}

        {mappings.length === 0 ? (
          <div className="dock-empty">
            <span className="dock-empty__title">No MIDI mappings</span>
            <span className="dock-empty__text">
              Right-click a knob and pick MIDI Learn, or start here, then move a control on your device.
            </span>
            <button type="button" onClick={() => setPickerOpen(true)} className={chipButtonClass("selected")}>
              + Learn new mapping
            </button>
          </div>
        ) : (
          <div className="midi-panel__table-scroll">
            <table className="midi-panel__table">
              <thead className="midi-panel__table-head">
                <tr>
                  <th className="midi-panel__table-head-cell">Device</th>
                  <th className="midi-panel__table-head-cell">Ch</th>
                  <th className="midi-panel__table-head-cell">Type</th>
                  <th className="midi-panel__table-head-cell">#</th>
                  <th className="midi-panel__table-head-cell">Target</th>
                  <th className="midi-panel__table-head-cell">Depth</th>
                  <th className="midi-panel__table-head-cell midi-panel__table-head-cell--end" />
                </tr>
              </thead>
              <tbody>
                {mappings.map((m) => {
                  const relearning = midiLearnState.active && midiLearnState.relearnMappingId === m.id;
                  return (
                    <tr key={m.id} className="midi-panel__row">
                      {relearning ? (
                        <td colSpan={4} className="midi-panel__relearning-cell">
                          <span className="midi-panel__pulse-dot midi-panel__pulse-dot--inline" />
                          Listening…{" "}
                          <button
                            type="button"
                            onClick={() => void cancelMidiLearn()}
                            className="midi-panel__inline-cancel"
                          >
                            Cancel
                          </button>
                        </td>
                      ) : (
                        <>
                          <td className="midi-panel__cell">{m.deviceIdentifier || "—"}</td>
                          <td className="midi-panel__cell--muted">{m.channel}</td>
                          <td className="midi-panel__cell--muted">{MESSAGE_TYPE_LABELS[m.messageType]}</td>
                          <td className="midi-panel__cell--muted">
                            {m.messageType === "pitchBend" ? "—" : m.number}
                          </td>
                        </>
                      )}
                      <td className="midi-panel__cell">{mappingTargetLabel(m)}</td>
                      <td className="midi-panel__cell--depth">
                        {m.targetKind === "switchInput" ? (
                          // Queues the input. No takeover or depth applies.
                          <span className="midi-panel__cell-note">Selects input</span>
                        ) : m.targetKind === "buttonMacro" ? (
                          // Always momentary, so no takeover or depth.
                          <span className="midi-panel__cell-note">Press/hold</span>
                        ) : m.targetKind === "drumPad" ? (
                          <span className="midi-panel__cell-note">Velocity hit</span>
                        ) : isStepped(m.targetNodeId, m.targetParamId) ? (
                          <MidiTakeoverControls
                            mappingId={m.id}
                            relative={m.relative}
                            momentary={m.momentary}
                            takeoverMode={m.takeoverMode}
                            isCc={m.messageType === "controllerChange"}
                            isNote={m.messageType === "noteOn" || m.messageType === "noteOff"}
                          />
                        ) : (
                          <MidiMappingAmountRow mappingId={m.id} amount={m.amount} unipolar={m.unipolar} />
                        )}
                      </td>
                      <td className="midi-panel__actions-cell">
                        <button
                          type="button"
                          onClick={() => void startMidiRelearn(m.id)}
                          title="Relearn"
                          className="ghost-button midi-panel__relearn-button"
                        >
                          ↻
                        </button>
                        <button
                          type="button"
                          onClick={() => void removeMidiMapping(m.id)}
                          title="Remove"
                          className="ghost-button ghost-button--danger midi-panel__remove-button"
                        >
                          ✕
                        </button>
                      </td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          </div>
        )}
      </div>
    </div>
  );
}
