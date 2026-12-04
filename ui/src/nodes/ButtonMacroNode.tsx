/**
 * NodeKind::ButtonMacro — a bank of 1..16 user-named momentary buttons, each
 * with its own Control Out (a 0/1 gate) AND its own Midi Out (a fixed Note
 * On/Off on press/release) port — see Source/Nodes/ButtonMacroButtonProcessor.h.
 * Structurally MacroNode.tsx's own sibling: no inputs of any kind, buttons
 * added/removed/renamed at runtime (an explicit "+ Add Button" footer button
 * and a per-button remove control, capped at MAX_BUTTONS), and both the
 * node's own title and every button's label user-editable inline.
 *
 * Two differences from a Macro knob row: a press-and-hold pad instead of a
 * draggable ParamKnob (`onPointerDown` → pressButtonMacroButton(nodeId,
 * buttonId, true), `onPointerUp`/`onPointerLeave`/`onPointerCancel` →
 * ...(nodeId, buttonId, false) — the exact same live state a mapped MIDI
 * pad drives, see the button-macro design spec), and two Handles per button
 * instead of one. Since React Flow positions a Handle absolutely against
 * its own nearest `position: relative` ancestor (the same trick every other
 * per-row Handle in this codebase already relies on — see MacroNode.tsx's
 * KnobRow), the two ports each get their own thin `relative` sub-row below
 * the press pad rather than sharing one, so they land at genuinely
 * different heights instead of stacking on top of each other.
 *
 * Right-click a button for MIDI Learn — same per-row context-menu shape
 * MidiSwitchNode.tsx's own input rows already establish
 * (startMidiLearnForButtonMacro is beginLearnForSwitchInput's exact
 * analogue), plus a "Remove Mapping" entry once a mapping already targets
 * this button.
 *
 * Auto-sizes to its own content with no <NodeResizer>, same precedent
 * MacroNode.tsx/MixerNode/SequencerNode/LfoNode already set.
 */
import { memo, useEffect, useRef, useState } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import type { ButtonMacroButton, PortDescriptor } from "@/types";

// Mirrors ButtonMacroButtonProcessor::maxButtons — the frontend only uses
// this to disable the "+ Add Button" button once the cap is reached; the
// backend enforces it for real (addButtonMacroButton returns false past it).
const MAX_BUTTONS = 16;

/**
 * One button's whole block: an inline-renameable press-and-hold pad, a
 * remove button, and its own Control Out + Midi Out sub-rows. `controlPort`/
 * `midiPort` are looked up by id from the node's own ports —
 * ButtonMacroButtonProcessor::controlOutPortId/midiOutPortId derive both
 * from the button's own id, so this component just finds each by id rather
 * than computing one from the other itself.
 */
function ButtonRow({
  nodeId,
  button,
  controlPort,
  midiPort,
  canRemove,
}: {
  nodeId: number;
  button: ButtonMacroButton;
  controlPort: PortDescriptor | undefined;
  midiPort: PortDescriptor | undefined;
  canRemove: boolean;
}) {
  const isOverview = useIsOverview();
  const renameButtonMacroButton = useGraphStore((s) => s.renameButtonMacroButton);
  const removeButtonMacroButton = useGraphStore((s) => s.removeButtonMacroButton);
  const pressButtonMacroButton = useGraphStore((s) => s.pressButtonMacroButton);

  const [isEditing, setIsEditing] = useState(false);
  const [localName, setLocalName] = useState(button.name);
  const [isDown, setIsDown] = useState(false);
  const inputRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    if (!isEditing) setLocalName(button.name);
  }, [button.name, isEditing]);

  useEffect(() => {
    if (isEditing) inputRef.current?.select();
  }, [isEditing]);

  function commitName() {
    setIsEditing(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== button.name) {
      void renameButtonMacroButton(nodeId, button.id, trimmed);
    } else {
      setLocalName(button.name);
    }
  }

  // Mouse down/up drives the exact same live state a mapped MIDI pad does
  // (GraphModel::pressButtonMacroButton) — see this file's own top comment.
  // Guarded on isDown so a pointerup/pointerleave/pointercancel firing more
  // than once (or a leave-then-up pair) never sends a redundant release.
  // A ref, not a setState updater: an updater may run twice and must not
  // call the bridge.
  const downRef = useRef(false);
  function press(down: boolean) {
    if (downRef.current === down) return;
    downRef.current = down;
    setIsDown(down);
    void pressButtonMacroButton(nodeId, button.id, down);
  }

  // Unmounting mid-press (node deleted, group entered) still releases.
  const releaseRef = useRef(() => {});
  releaseRef.current = () => {
    if (downRef.current) void pressButtonMacroButton(nodeId, button.id, false);
  };
  useEffect(() => () => releaseRef.current(), []);

  const midiLearnState = useGraphStore((s) => s.midiLearnState);
  const startMidiLearnForButtonMacro = useGraphStore((s) => s.startMidiLearnForButtonMacro);
  const cancelMidiLearn = useGraphStore((s) => s.cancelMidiLearn);
  const removeMidiMapping = useGraphStore((s) => s.removeMidiMapping);
  const mapping = useGraphStore((s) =>
    controlPort
      ? s.midiMappings.find(
          (m) => m.targetKind === "buttonMacro" && m.targetNodeId === nodeId && m.targetPortId === controlPort.id
        )
      : undefined
  );
  const isMidiLearningThis =
    midiLearnState.active &&
    midiLearnState.targetKind === "buttonMacro" &&
    midiLearnState.targetNodeId === nodeId &&
    midiLearnState.targetPortId === controlPort?.id;
  const toggleMidiLearn = () => {
    if (isMidiLearningThis) void cancelMidiLearn();
    else if (controlPort) void startMidiLearnForButtonMacro(nodeId, controlPort.id);
  };

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>
        <div className="button-macro-node__button">
          <div className="button-macro-node__button-row node-list__row">
            <div className="button-macro-node__button-name">
              {isEditing ? (
                <input
                  ref={inputRef}
                  type="text"
                  className="nodrag field-input button-macro-node__rename-input"
                  value={localName}
                  onChange={(e) => setLocalName(e.target.value)}
                  onBlur={commitName}
                  onKeyDown={(e) => {
                    if (e.key === "Enter") e.currentTarget.blur();
                    if (e.key === "Escape") {
                      setLocalName(button.name);
                      setIsEditing(false);
                    }
                  }}
                  onPointerDown={(e) => e.stopPropagation()}
                />
              ) : (
                <button
                  type="button"
                  className={`nodrag button-macro-node__pad ${
                    isDown ? "button-macro-node__pad--down" : "button-macro-node__pad--idle"
                  }`}
                  onPointerDown={(e) => {
                    e.stopPropagation();
                    (e.currentTarget as Element).setPointerCapture?.(e.pointerId);
                    press(true);
                  }}
                  onPointerUp={() => press(false)}
                  onPointerLeave={() => press(false)}
                  onPointerCancel={() => press(false)}
                  onDoubleClick={(e) => {
                    e.stopPropagation();
                    setIsEditing(true);
                  }}
                  title="Hold to press. Double-click to rename."
                >
                  <span className="button-macro-node__pad-label">{button.name}</span>
                  {isMidiLearningThis && (
                    <span
                      className="midi-learn-dot"
                      title="Listening for MIDI…"
                    />
                  )}
                  {!isMidiLearningThis && mapping && (
                    <span className="button-macro-node__midi-mapped-dot" title="Mapped to a MIDI controller" />
                  )}
                </button>
              )}
            </div>

            {/* Overview panel: removes an actual button (and its Control
                Out + Midi Out ports) — structural, hidden here for the
                same "add/remove" reason every self-growing-port node in
                this app suppresses it. */}
            {!isOverview && (
              <button
                type="button"
                onClick={() => void removeButtonMacroButton(nodeId, button.id)}
                disabled={!canRemove}
                className={chipButtonClass("neutral")}
                title={canRemove ? "Remove this button" : "A Button Macro always keeps at least one button"}
              >
                ✕
              </button>
            )}
          </div>

          {/* Overview panel: this block is nothing but two port labels and
              their connector dots, and no wires exist there — so the whole
              row goes rather than leaving "Control"/"MIDI" captions
              pointing at nothing. Same treatment DeviceNode's shared
              PortRow gets. */}
          {!isOverview && (
            <div className="button-macro-node__ports">
              {controlPort && (
                <div className="button-macro-node__port-row">
                  <span>Control</span>
                  <Handle
                    id={String(controlPort.id)}
                    type="source"
                    position={Position.Right}
                    data-port-kind={controlPort.kind}
                    className="button-macro-node__handle port-handle"
                    style={{ "--port-color": PORT_COLORS[controlPort.kind] } as React.CSSProperties}
                  />
                </div>
              )}
              {midiPort && (
                <div className="button-macro-node__port-row">
                  <span>MIDI</span>
                  <Handle
                    id={String(midiPort.id)}
                    type="source"
                    position={Position.Right}
                    data-port-kind={midiPort.kind}
                    className="button-macro-node__handle port-handle"
                    style={{ "--port-color": PORT_COLORS[midiPort.kind] } as React.CSSProperties}
                  />
                </div>
              )}
            </div>
          )}
        </div>
      </RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="button-macro-node__context-menu popup-surface popup-menu">
          <RadixContextMenu.Item
            onSelect={toggleMidiLearn}
            className="button-macro-node__context-menu-item popup-surface__item"
          >
            {isMidiLearningThis ? "Cancel MIDI Learn" : "MIDI Learn"}
          </RadixContextMenu.Item>
          {mapping && (
            <RadixContextMenu.Item
              onSelect={() => void removeMidiMapping(mapping.id)}
              className="button-macro-node__context-menu-item popup-surface__item"
            >
              Remove Mapping
            </RadixContextMenu.Item>
          )}
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}

function ButtonMacroNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const addButtonMacroButton = useGraphStore((s) => s.addButtonMacroButton);

  const buttons = data.buttonMacroButtons ?? [];
  const portById = new Map(data.ports.map((p) => [p.id, p]));
  // Control Out port id = 2*id-1, Midi Out port id = 2*id — see
  // ButtonMacroButtonProcessor::controlOutPortId/midiOutPortId.
  const controlPortIdFor = (buttonId: number) => 2 * buttonId - 1;
  const midiPortIdFor = (buttonId: number) => 2 * buttonId;

  return (
    <div className={`button-macro-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="button-macro-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Button Macro" />
      </div>

      <div className="button-macro-node__buttons node-list">
        {buttons.map((button) => (
          <ButtonRow
            key={button.id}
            nodeId={nodeId}
            button={button}
            controlPort={portById.get(controlPortIdFor(button.id))}
            midiPort={portById.get(midiPortIdFor(button.id))}
            canRemove={buttons.length > 1}
          />
        ))}
      </div>

      {/* Overview panel: mints an actual new button (and its Control Out +
          Midi Out ports) — hidden for the same "structural" reason the
          per-button remove button above is. */}
      {!isOverview && (
        <div className="button-macro-node__footer node-box__params">
          <button
            type="button"
            onClick={() => void addButtonMacroButton(nodeId)}
            disabled={buttons.length >= MAX_BUTTONS}
            className={ADD_ROW_BUTTON_CLASS}
            title={
              buttons.length >= MAX_BUTTONS
                ? `A Button Macro node holds at most ${MAX_BUTTONS} buttons`
                : "Add another button"
            }
          >
            + Add Button{buttons.length >= MAX_BUTTONS ? ` (${MAX_BUTTONS} max)` : ""}
          </button>
        </div>
      )}
    </div>
  );
}

export const ButtonMacroNode = memo(ButtonMacroNodeImpl);
