/**
 * MidiPane — the dock's MIDI mapping tab (M-MIDI.7, dock/BottomDock.tsx),
 * shown by TransportBar.tsx's MidiPanelButton or the dock's own tab.
 * Lists every captured MidiMapping with per-row depth editing (reuses
 * DeviceNode.tsx's MidiMappingAmountRow — same amber knob the param's own
 * popover already shows) for a continuous target, or a takeover-mode
 * selector plus a "Rel" relative-encoder toggle (CC only, M-MIDI.9) and a
 * "Mom" momentary/pad toggle (note only, M-MIDI.10) — MidiTakeoverControls —
 * for a stepped/boolean one — the two are mutually exclusive per row, same
 * isStepped() gate that already chose between them pre-M-MIDI.9.
 * Also a "Relearn" button (rebinds source, keeps target/depth), and a "✕"
 * remove button, plus a "+ Learn new mapping" picker that starts a fresh
 * capture against any node's param without having to find and right-click
 * the right knob on canvas. M-MIDI.11: a capture/relearn that collides with
 * an existing mapping's source is BLOCKED by the backend rather than
 * completed — this panel is the one place that surfaces why (a small red
 * "Learn blocked" line, driven by midiLearnState.conflictMappingId).
 *
 * Device selection deliberately stays in Settings > MIDI, not duplicated
 * here — this panel is entirely about the mapping list.
 *
 * "+ Learn" sits in the dock header like every tab's tools; the table
 * scrolls in the body at whatever height the dock has.
 */
import { useEffect, useMemo, useState } from "react";
import { useGraphStore, useNodesIgnoringPosition } from "@/store";
import { LABELS } from "@/Palette";
import { MidiMappingAmountRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DockHeader } from "@/dock/dockSlots";
import { SWITCH_STOP_PORT_ID } from "@/nodes/midiSwitchShared";
import type { MidiMapping, MidiMappingMessageType, MidiTakeoverMode, NodeKind } from "@/types";
import { Select } from "@/lib/Select";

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

// M-MIDI.9/M-MIDI.10: the stepped/boolean-target counterpart to
// MidiMappingAmountRow below — a continuous target's depth knob has nothing
// to reconcile (M-MIDI.5's additive-modulation path never jumps), so
// takeover mode only ever applies here. `relative`/`momentary` each hide the
// mode selector outright rather than disabling it — neither has an absolute
// position to reconcile, so a mode choice would be dead UI, not just an
// inert one (see MidiMapping.relative/.momentary's own comments). The "Rel"
// toggle only ever shows for a CC mapping (relative encoding is a CC-only
// hardware concept); "Mom" only ever shows for a noteOn/noteOff mapping
// (momentary/pad control is a note-only concept) — the two toggles are
// already mutually exclusive per row for that reason, no need to also hide
// one when the other is set.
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

// LABELS only covers PALETTE_KINDS (draggable palette entries) — a mapping
// can target a Group/GroupInput/GroupOutput's own exposed param too, none
// of which have a palette entry, so this falls back to the raw kind string
// rather than widening LABELS itself for a display-only concern.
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

  // Every node's every param, flattened into one searchable list — lets
  // "Learn new mapping" target any knob without leaving the panel to find
  // and right-click it on canvas.
  const targetOptions = useMemo(
    () =>
      nodes.flatMap((n) =>
        n.data.params.map((p) => ({
          value: `${n.data.id}:${p.id}`,
          label: `${n.data.name?.trim() || nodeKindLabel(n.data.kind)} — ${p.name}`,
        }))
      ),
    [nodes]
  );

  function targetLabel(nodeId: number, paramId: number): string {
    const node = nodes.find((n) => n.data.id === nodeId);
    if (!node) return "(deleted)";
    const param = node.data.params.find((p) => p.id === paramId);
    return `${node.data.name?.trim() || nodeKindLabel(node.data.kind)} — ${param?.name ?? "?"}`;
  }

  // Post-M-MIDI.11 addition: targetLabel's port-based analogue — looks up a
  // port instead of a param. Shared by switchInput AND (Button Macro
  // addition) buttonMacro targets, both of which key off targetPortId
  // rather than targetParamId.
  function portTargetLabel(nodeId: number, portId: number): string {
    const node = nodes.find((n) => n.data.id === nodeId);
    if (!node) return "(deleted)";
    const port = node.data.ports.find((p) => p.id === portId);
    // A Clips node's Stop row is a pseudo-port, never in the port list.
    const portName = portId === SWITCH_STOP_PORT_ID ? "Stop" : (port?.name ?? "?");
    return `${node.data.name?.trim() || nodeKindLabel(node.data.kind)} — ${portName}`;
  }

  // Picks targetLabel or portTargetLabel per a mapping's own targetKind —
  // every per-row/conflict display below goes through this rather than
  // checking targetKind at each call site.
  function mappingTargetLabel(m: MidiMapping): string {
    return m.targetKind === "switchInput" || m.targetKind === "buttonMacro"
      ? portTargetLabel(m.targetNodeId, m.targetPortId)
      : targetLabel(m.targetNodeId, m.targetParamId);
  }

  // An orphaned mapping (target node/param gone) is treated the same as a
  // stepped one - no real route exists for it either way, so no depth
  // knob to show - matching GraphModel::republishModulationRoutes' own
  // silent-skip of an unknown target.
  function isStepped(nodeId: number, paramId: number): boolean {
    const param = nodes.find((n) => n.data.id === nodeId)?.data.params.find((p) => p.id === paramId);
    return param?.stepped ?? true;
  }

  const listeningForNew = midiLearnState.active && !midiLearnState.relearnMappingId;

  // M-MIDI.11: only meaningful right after a session just ended blocked —
  // see MidiLearnStateEvent.conflictMappingId's own comment. Cleared by the
  // backend itself the instant the next learn session starts, so this needs
  // no local dismiss/timeout state of its own.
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
              className={chipButtonClass("neutral")}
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
                options={targetOptions}
                onChange={(v) => {
                  const [nodeId, paramId] = v.split(":").map(Number);
                  void startMidiLearn(nodeId, paramId);
                  setPickerOpen(false);
                }}
              />
              <button type="button" onClick={() => setPickerOpen(false)} className={chipButtonClass("neutral")}>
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
                {midiLearnState.targetKind === "switchInput" || midiLearnState.targetKind === "buttonMacro"
                  ? portTargetLabel(midiLearnState.targetNodeId ?? 0, midiLearnState.targetPortId ?? 0)
                  : targetLabel(midiLearnState.targetNodeId ?? 0, midiLearnState.targetParamId ?? 0)}
                …
                <button type="button" onClick={() => void cancelMidiLearn()} className={chipButtonClass("neutral")}>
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
                          // Post-M-MIDI.11 addition: a switch-input mapping just queues the
                          // mapped input the same way clicking it does — no absolute position
                          // to reconcile (no takeover mode) and no ModulationRouter route (no
                          // depth knob), so neither control below applies — see
                          // MidiMappingTargetKind's own comment in MidiMappingManager.h.
                          <span className="midi-panel__cell-note">Selects input</span>
                        ) : m.targetKind === "buttonMacro" ? (
                          // Button Macro addition: a buttonMacro mapping is always momentary
                          // (forced server-side at capture — see MidiMappingTargetKind's own
                          // comment) and has no absolute position to reconcile and no
                          // ModulationRouter route either, same "neither control applies"
                          // story as switchInput just above.
                          <span className="midi-panel__cell-note">Press/hold</span>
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
