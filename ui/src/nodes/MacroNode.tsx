/**
 * NodeKind::Macro — a bank of 1..16 plain user-driven control knobs, each
 * with its own Control Out port (see Source/Nodes/MacroProcessor.h). No
 * fixed input ports, so there's no separate left-hand port column: every row
 * is one knob paired with its own output Handle on the right. A knob's own
 * value can ALSO be a modulation target (another Macro's knob, a Lfo, etc.
 * can drive it) — the same "mod" toggle every other continuous knob offers,
 * via ParamKnob/GraphModel::setControlTarget — so a row with one wired grows
 * a target Handle on the left, matching wherever the mod-in port actually
 * landed rather than a fixed column of its own.
 *
 * Bespoke rather than generic DeviceNode for two reasons DeviceNode has no
 * way to express: knobs are added/removed at runtime (an explicit "+ Add
 * Knob" button and a per-knob remove control, capped at MAX_KNOBS), and both
 * the node's own title and every individual knob's label are user-editable
 * inline. The rename gesture is double-click-to-edit, committed on blur or
 * Enter and abandoned on Escape — the same local-state-then-commit pattern
 * GroupNode.tsx's own title already uses, applied a second time per knob.
 *
 * Auto-sizes to its own content with no <NodeResizer>, the same
 * "the content decides the width" precedent MixerNode/SequencerNode/LfoNode
 * already set.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { ParamKnob, RevealButton, useNodeRenameRequest } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor, PortDescriptor } from "@/types";

// Mirrors MacroProcessor::maxKnobs — the frontend only uses this to disable
// the "+ Add Knob" button once the cap is reached; the backend enforces it
// for real (addMacroKnob returns false past it).
const MAX_KNOBS = 16;

/**
 * One knob row: an inline-renameable label, the knob itself, a remove
 * button, the knob's own Control Out Handle, and — once modulated — a
 * target Handle for its mod-in port. `knobIndex` is 1-based and is BOTH the
 * param id and the port id of the knob's OWN output (see MacroProcessor.h)
 * — the backend keeps those two numbers identical by construction, so this
 * component doesn't need to look one up from the other. The mod-in port id
 * (`param.mappedControlPort`) is a separate number entirely, minted by
 * setControlTarget only once a modulation source is actually wired in.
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
  // The Macro lives inside a Group, so the knob gets the "grp" corner.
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
      {/* This knob's own value can ALSO be a modulation target (a Lfo,
          NoiseModulator, or another Macro knob can drive it) — same "mod"
          toggle/target Handle every other continuous knob offers, just
          rendered on the left since this row's own output Handle already
          owns the right (below). */}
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
          // The knob below renders its own name too, so this row's label is
          // the ParamKnob itself — double-clicking anywhere on the knob's
          // wrapper starts a rename.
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

      {/* Overview panel: removes an actual knob (and its Control Out port)
          — structural, hidden here for the same "add/remove" reason every
          self-growing-port node in this app suppresses it. */}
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

      {/* This knob's own modulation output. Same Handle shape/colour
          convention as DeviceNode's shared PortRow, inlined here because a
          Macro row pairs its port with a knob rather than standing alone. */}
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

  // Knob N is param id N and Control Out port id N (MacroProcessor.h), and
  // the backend keeps those ids dense — so the param list IS the knob list,
  // in order, and each one's port is found by matching id.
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
        {/* Overview panel: MacroNode predates NodeTitle (DeviceNode.tsx)
            and keeps its own bespoke title markup above, so it renders
            RevealButton directly rather than inheriting it — see that
            button's own comment for the full rationale. */}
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

      {/* Overview panel: mints an actual new knob (and its Control Out
          port) — hidden for the same "structural" reason the per-knob
          remove button above is. The whole footer goes rather than an
          empty bordered strip being left behind. */}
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
