/**
 * Group Input / Group Output — node grouping. Exactly one of each lives
 * inside a group (auto-created alongside it, see
 * ProjectController::createGroup), rendered by this one component
 * parameterized on `data.kind` — see store.ts's FLOW_TYPE mapping both
 * kinds to the shared "groupio" React Flow type.
 *
 * Unlike every other node kind, this one's port list is directly
 * user-editable from the node itself: a "+ Add Port" control mints a new
 * named, typed port (mirrored onto the parent Group's own boundary ports
 * by the backend — see ProjectController::addGroupPort), and each existing
 * port can be renamed (click its label) or removed ("✕").
 *
 * Control is offered in the kind picker below too, alongside Audio/MIDI —
 * a Control-kind boundary port lets an outside modulation source (an LFO,
 * a Macro knob, ...) reach into the group's interior, or an inner source
 * reach out, by crossing the group boundary as a genuine third port kind,
 * the same way Audio/MIDI already do. Unlike those two, a Control edge
 * never becomes a real AudioProcessorGraph connection — GraphModel::
 * republishModulationRoutes chases a Control edge landing on one of these
 * boundary ports through to whatever real (node, port) is wired on the
 * OTHER side of the matching GroupInput/GroupOutput port
 * (resolveModulationSource/resolveModulationTarget), rather than
 * wireLiveConnection's live-graph-node redirect (resolveLiveEndpoint),
 * which only ever applies to Audio/MIDI.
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

  // Shift+hover-to-delete preview — same "hovering an occupied input
  // previews the wire that a hot-swap drop would replace" behavior
  // DeviceNode.tsx's own PortRow establishes; see that component's own
  // comment for the full rationale, mirrored here verbatim since Group
  // Input's boundary ports are real, independently-wireable inputs too.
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
      {/* Overview panel: no wires exist there, so a connector dot points at
          nothing — dropped for the same reason DeviceNode's shared PortRow
          disappears entirely. The row itself stays: a boundary port's name
          is inline-renameable, which is a control, not topology. */}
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
  // A Group Input's own ports are all declared Out-direction (they feed
  // members); a Group Output's are all In-direction (they collect from
  // members) — see GraphTypes.h's NodeKind::Group comment. Rendered as a
  // single column each, not split in two like DeviceNode's PortRow grid,
  // since there's only ever one direction present on this node kind.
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

      {/* Overview panel: minting a new boundary port is a structural change,
          same category as the mod/grp chips and every other add/remove
          control the Overview hides. */}
      {!isOverview && <AddPortForm ioNodeId={nodeId} direction={isInput ? "out" : "in"} />}
    </div>
  );
}

export const GroupIONode = memo(GroupIONodeImpl);
