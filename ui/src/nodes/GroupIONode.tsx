/**
 * Group Input and Group Output, one of each per group.
 * Rendered by one component, switched on data.kind.
 * Ports are user-editable and mirrored onto the Group.
 * Control edges never become AudioProcessorGraph connections.
 * GraphModel::republishModulationRoutes resolves them through boundary ports.
 */
import { memo, useEffect, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { useIsOverview } from "@/OverviewContext";
import type { PortDescriptor, PortKind } from "@/types";

const KIND_OPTIONS: { value: PortKind; label: string }[] = [
  { value: "audio", label: "Audio" },
  { value: "midi", label: "MIDI" },
  { value: "control", label: "Control" },
];

function GroupPortRow({ ioNodeId, port }: { ioNodeId: number; port: PortDescriptor }) {
  const isOverview = useIsOverview();
  const isInput = port.direction === "in";
  const color = PORT_COLORS[port.kind];
  const renameGroupPort = useGraphStore((s) => s.renameGroupPort);
  const removeGroupPort = useGraphStore((s) => s.removeGroupPort);
  const setPendingDeleteEdge = useGraphStore((s) => s.setPendingDeleteEdge);

  const [isEditing, setIsEditing] = useState(false);
  const [localName, setLocalName] = useState(port.name);
  const [isHovering, setIsHovering] = useState(false);

  function commit() {
    setIsEditing(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== port.name) void renameGroupPort(ioNodeId, port.id, trimmed);
    else setLocalName(port.name);
  }

  // Shift+hover previews wire replacement, as in PortRow.
  useEffect(() => {
    if (!isInput || !isHovering) return;
    function onKeyChange(e: KeyboardEvent) {
      if (e.key !== "Shift") return;
      if (e.type !== "keydown") {
        setPendingDeleteEdge(null);
        return;
      }
      const edge = useGraphStore
        .getState()
        .edges.find((ed) => ed.target === String(ioNodeId) && ed.targetHandle === String(port.id));
      setPendingDeleteEdge(edge ? Number(edge.id) : null);
    }
    window.addEventListener("keydown", onKeyChange);
    window.addEventListener("keyup", onKeyChange);
    return () => {
      window.removeEventListener("keydown", onKeyChange);
      window.removeEventListener("keyup", onKeyChange);
    };
  }, [isInput, isHovering, ioNodeId, port.id, setPendingDeleteEdge]);

  function onPointerEnter(e: React.PointerEvent) {
    setIsHovering(true);
    if (!isInput || !e.shiftKey) return;
    const edge = useGraphStore
      .getState()
      .edges.find((ed) => ed.target === String(ioNodeId) && ed.targetHandle === String(port.id));
    if (edge) setPendingDeleteEdge(Number(edge.id));
  }
  function onPointerLeave() {
    setIsHovering(false);
    if (!isInput) return;
    setPendingDeleteEdge(null);
  }

  return (
    <div
      className="group-io-node__port-row"
      onPointerEnter={isInput ? onPointerEnter : undefined}
      onPointerLeave={isInput ? onPointerLeave : undefined}
    >
      {/* Overview has no wires, so no dot. */}
      {!isOverview && (
        <Handle
          id={String(port.id)}
          type={isInput ? "target" : "source"}
          position={isInput ? Position.Left : Position.Right}
          data-port-kind={port.kind}
          className="group-io-node__handle port-handle"
          style={{ "--port-color": color } as React.CSSProperties}
        />
      )}
      {isEditing ? (
        <input
          type="text"
          autoFocus
          className="nodrag field-input group-io-node__port-name-input"
          value={localName}
          onChange={(e) => setLocalName(e.target.value)}
          onBlur={commit}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") {
              setLocalName(port.name);
              setIsEditing(false);
            }
          }}
        />
      ) : (
        <span
          className={`truncate-fill group-io-node__port-name ${isInput ? "" : "group-io-node__port-name--right"}`}
          onClick={() => setIsEditing(true)}
          title="Click to rename"
        >
          {port.name}
        </span>
      )}
      <button
        type="button"
        onClick={() => void removeGroupPort(ioNodeId, port.id)}
        className={chipButtonClass("neutral", "group-io-node__remove-button")}
        title="Remove this port"
      >
        ✕
      </button>
    </div>
  );
}

function AddPortForm({ ioNodeId, direction }: { ioNodeId: number; direction: "in" | "out" }) {
  const addGroupPort = useGraphStore((s) => s.addGroupPort);
  const [isOpen, setIsOpen] = useState(false);
  const [name, setName] = useState("");
  const [kind, setKind] = useState<PortKind>("audio");

  if (!isOpen) {
    return (
      <button
        type="button"
        onClick={() => setIsOpen(true)}
        className={`nodrag group-io-node__add-trigger ${
          direction === "out" ? "group-io-node__add-trigger--right" : ""
        }`}
      >
        + Add Port
      </button>
    );
  }

  async function submit() {
    const trimmed = name.trim();
    if (!trimmed) return;
    await addGroupPort(ioNodeId, kind, trimmed);
    setName("");
    setIsOpen(false);
  }

  return (
    <div className="nodrag group-io-node__add-form">
      <input
        type="text"
        autoFocus
        placeholder="Port name"
        className="field-input group-io-node__add-input"
        value={name}
        onChange={(e) => setName(e.target.value)}
        onKeyDown={(e) => {
          if (e.key === "Enter") void submit();
          if (e.key === "Escape") setIsOpen(false);
        }}
      />
      <div className="group-io-node__kind-row">
        {KIND_OPTIONS.map((o) => (
          <button
            key={o.value}
            type="button"
            onClick={() => setKind(o.value)}
            className={chipButtonClass(kind === o.value ? "selected" : "neutral", "group-io-node__kind-button")}
          >
            {o.label}
          </button>
        ))}
      </div>
      <div className="group-io-node__kind-row">
        <button
          type="button"
          onClick={() => void submit()}
          className={chipButtonClass("selected", "group-io-node__submit-button")}
        >
          Add
        </button>
        <button
          type="button"
          onClick={() => setIsOpen(false)}
          className={chipButtonClass("neutral", "group-io-node__cancel-button")}
        >
          Cancel
        </button>
      </div>
    </div>
  );
}

function GroupIONodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const isInput = data.kind === "groupInput";
  // Group Input ports are Out, Group Output In.
  // One direction only, so one column.
  const ports = data.ports;

  return (
    <div className={`group-io-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="group-io-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={isInput ? "Group Input" : "Group Output"} />
      </div>

      <div className="group-io-node__ports">
        {ports.map((p) => (
          <GroupPortRow key={p.id} ioNodeId={nodeId} port={p} />
        ))}
      </div>

      {/* Structural, so hidden in the Overview. */}
      {!isOverview && <AddPortForm ioNodeId={nodeId} direction={isInput ? "out" : "in"} />}
    </div>
  );
}

export const GroupIONode = memo(GroupIONodeImpl);
