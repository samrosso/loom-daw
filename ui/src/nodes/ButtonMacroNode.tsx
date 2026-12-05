/**
 * ButtonMacro: 1 to 16 momentary buttons.
 * Each has its own Control Out and Midi Out.
 * A pad press drives the same state as MIDI.
 * Port sub-rows are `relative` so Handles don't stack.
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

// Mirrors ButtonMacroButtonProcessor::maxButtons. Backend enforces it.
const MAX_BUTTONS = 16;

/** One button: pad, remove button and two ports. */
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

  // isDown guard blocks redundant releases.
  // A ref, since updaters may run twice.
  const downRef = useRef(false);
  function press(down: boolean) {
    if (downRef.current === down) return;
    downRef.current = down;
    setIsDown(down);
    void pressButtonMacroButton(nodeId, button.id, down);
  }

  // Unmounting mid-press still releases.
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

            {/* Structural, so hidden in the overview panel. */}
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

          {/* Overview has no wires, so no port row. */}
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
  // Control Out is 2*id-1, Midi Out 2*id.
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

      {/* Structural, so hidden in the overview panel. */}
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
