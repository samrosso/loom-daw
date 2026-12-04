/**
 * Macro: 1 to 16 knobs, each with Control Out.
 * A knob can also be a modulation target.
 * Knobs add, remove and rename at runtime.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { ParamKnob, RevealButton, useNodeRenameRequest } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor, PortDescriptor } from "@/types";

// Mirrors MacroProcessor::maxKnobs. Backend enforces it.
const MAX_KNOBS = 16;

/**
 * One knob row. `knobIndex` is param id and out port id.
 * The mod-in port id is param.mappedControlPort.
 */
function KnobRow({
  nodeId,
  knobIndex,
  param,
  port,
  canRemove,
  canExposeToGroup,
}: {
  nodeId: number;
  knobIndex: number;
  param: ParamDescriptor;
  port: PortDescriptor | undefined;
  canRemove: boolean;
  // In a Group, so show "grp".
  canExposeToGroup: boolean;
}) {
  const isOverview = useIsOverview();
  const renameMacroKnob = useGraphStore((s) => s.renameMacroKnob);
  const removeMacroKnob = useGraphStore((s) => s.removeMacroKnob);

  const [isEditing, setIsEditing] = useState(false);
  const [localName, setLocalName] = useState(param.name);
  const inputRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    if (!isEditing) setLocalName(param.name);
  }, [param.name, isEditing]);

  useEffect(() => {
    if (isEditing) inputRef.current?.select();
  }, [isEditing]);

  function commitName() {
    setIsEditing(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== param.name) {
      void renameMacroKnob(nodeId, knobIndex, trimmed);
    } else {
      setLocalName(param.name);
    }
  }

  return (
    <div className="macro-node__knob-row node-list__row">
      {/* Mod target handle on the left; output owns right. */}
      {param.mappedControlPort !== undefined && !isOverview && (
        <Handle
          id={String(param.mappedControlPort)}
          type="target"
          position={Position.Left}
          data-port-kind="control"
          className="macro-node__handle port-handle"
          style={{ "--port-color": PORT_COLORS.control } as React.CSSProperties}
        />
      )}

      <div className="macro-node__knob-name">
        {isEditing ? (
          <input
            ref={inputRef}
            type="text"
            className="nodrag field-input macro-node__knob-name-input"
            value={localName}
            onChange={(e) => setLocalName(e.target.value)}
            onBlur={commitName}
            onKeyDown={(e) => {
              if (e.key === "Enter") e.currentTarget.blur();
              if (e.key === "Escape") {
                setLocalName(param.name);
                setIsEditing(false);
              }
            }}
            onPointerDown={(e) => e.stopPropagation()}
          />
        ) : (
          // Double-clicking the knob wrapper starts rename.
          <div
            onDoubleClick={(e) => {
              e.stopPropagation();
              setIsEditing(true);
            }}
            title="Double-click to rename this knob"
          >
            <ParamKnob
              nodeId={nodeId}
              paramId={param.id}
              name={param.name}
              value={param.value}
              rangeStart={param.rangeStart}
              rangeEnd={param.rangeEnd}
              resetValue={param.resetValue}
              stepped={param.stepped}
              logarithmic={param.logarithmic}
              mappedControlPort={param.mappedControlPort}
              kind="macro"
              exposedToGroup={param.exposedToGroup}
              canExposeToGroup={canExposeToGroup}
            />
          </div>
        )}
      </div>

      {/* Structural, so hidden in the Overview. */}
      {!isOverview && (
        <button
          type="button"
          onClick={() => void removeMacroKnob(nodeId, knobIndex)}
          disabled={!canRemove}
          className={chipButtonClass("neutral")}
          title={
            canRemove
              ? "Remove this knob"
              : "A Macro node always keeps at least one knob"
          }
        >
          ✕
        </button>
      )}

      {/* This knob's output, styled like PortRow. */}
      {port && !isOverview && (
        <Handle
          id={String(port.id)}
          type="source"
          position={Position.Right}
          data-port-kind={port.kind}
          className="macro-node__handle port-handle"
          style={{ "--port-color": PORT_COLORS[port.kind] } as React.CSSProperties}
        />
      )}
    </div>
  );
}

function MacroNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const addMacroKnob = useGraphStore((s) => s.addMacroKnob);
  const renameMacroNode = useGraphStore((s) => s.renameMacroNode);

  const [isEditingName, setIsEditingName] = useState(false);
  const [localName, setLocalName] = useState(data.name?.trim() || "Macro");
  const inputRef = useRef<HTMLInputElement>(null);
  useNodeRenameRequest(nodeId, useCallback(() => setIsEditingName(true), []));

  useEffect(() => {
    if (!isEditingName) setLocalName(data.name?.trim() || "Macro");
  }, [data.name, isEditingName]);

  useEffect(() => {
    if (isEditingName) inputRef.current?.select();
  }, [isEditingName]);

  function commitName() {
    setIsEditingName(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== data.name) void renameMacroNode(nodeId, trimmed);
    else setLocalName(data.name?.trim() || "Macro");
  }

  // Knob N is param N and out port N, dense.
  const knobs = data.params.filter((p) => p.id >= 1 && p.id <= MAX_KNOBS);
  const portById = new Map(data.ports.map((p) => [p.id, p]));

  return (
    <div className={`macro-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="macro-node__header node-box__header">
        {isEditingName ? (
          <input
            ref={inputRef}
            type="text"
            className="nodrag macro-node__title-input"
            value={localName}
            onChange={(e) => setLocalName(e.target.value)}
            onBlur={commitName}
            onKeyDown={(e) => {
              if (e.key === "Enter") e.currentTarget.blur();
              if (e.key === "Escape") {
                setLocalName(data.name?.trim() || "Macro");
                setIsEditingName(false);
              }
            }}
            onPointerDown={(e) => e.stopPropagation()}
          />
        ) : (
          <span
            className="truncate-fill macro-node__title"
            onDoubleClick={(e) => {
              e.stopPropagation();
              setIsEditingName(true);
            }}
            title="Double-click to rename"
          >
            {localName}
          </span>
        )}
        {/* Own title markup, so RevealButton goes here. */}
        {isOverview && <RevealButton nodeId={nodeId} />}
      </div>

      <div className="macro-node__knobs node-list">
        {knobs.map((param) => (
          <KnobRow
            key={param.id}
            nodeId={nodeId}
            knobIndex={param.id}
            param={param}
            port={portById.get(param.id)}
            canRemove={knobs.length > 1}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        ))}
      </div>

      {/* Structural, so the whole footer hides. */}
      {!isOverview && (
        <div className="macro-node__footer node-box__params">
          <button
            type="button"
            onClick={() => void addMacroKnob(nodeId)}
            disabled={knobs.length >= MAX_KNOBS}
            className={ADD_ROW_BUTTON_CLASS}
            title={
              knobs.length >= MAX_KNOBS
                ? `A Macro node holds at most ${MAX_KNOBS} knobs`
                : "Add another knob"
            }
          >
            + Add Knob{knobs.length >= MAX_KNOBS ? ` (${MAX_KNOBS} max)` : ""}
          </button>
        </div>
      )}
    </div>
  );
}

export const MacroNode = memo(MacroNodeImpl);
