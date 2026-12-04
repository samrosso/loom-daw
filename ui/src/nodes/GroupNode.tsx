/**
 * The collapsed Group box — node grouping. Its `data.ports` are real,
 * ordinary NodeDescriptor ports (mirrored 1:1 from whatever the group's
 * Group Input/Output children currently declare — see
 * ProjectController::addGroupPort), not synthesized on the frontend, so
 * this renders almost exactly like DeviceNode: reuses PortRow unchanged.
 *
 * Two things it adds on top of DeviceNode's shape: an editable title
 * (double-click to rename, mirrors TempoField's local-state-then-commit-
 * on-blur pattern in Canvas.tsx) and an explicit "Enter ▸" button that
 * navigates the canvas into the group's own scope (store.ts's
 * groupViewStack). Double-click-to-rename and click-to-enter are kept as
 * two separate, deliberate gestures (title vs. a dedicated button) rather
 * than one ambient "double-click the body" handler, the same way
 * PianoRollNode.tsx uses an explicit "Edit" button rather than an ambient
 * double-click — doing both on the node body would conflict.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { ParamKnob, PortRow, RevealButton, useNodeRenameRequest } from "@/nodes/DeviceNode";
import { useIsOverview } from "@/OverviewContext";
import type { ParamDescriptor } from "@/types";

function portsByDirection(data: LoomNode["data"], direction: "in" | "out") {
  return data.ports.filter((p) => p.direction === direction);
}

// A Group knob is a copy of a member's param (same name, range, value),
// but it lives on a "group" node, so ParamKnob's kind-keyed lookups (value
// format, stepped option labels, note-division menus) would miss. Follows
// the mirror back to the real member node, through nested Groups, and
// returns that node's kind. A primitive, so it is a safe zustand selector.
function mirrorSourceKind(nodes: LoomNode[], param: ParamDescriptor): string | undefined {
  let nodeId = param.groupExposedFromNode;
  let paramId = param.groupExposedFromParam;
  for (let depth = 0; depth < 32 && nodeId !== undefined; depth++) {
    const node = nodes.find((n) => Number(n.id) === nodeId);
    if (!node) return undefined;
    if (node.data.kind !== "group") return node.data.kind;
    const next = node.data.params.find((q) => q.id === paramId);
    nodeId = next?.groupExposedFromNode;
    paramId = next?.groupExposedFromParam;
  }
  return undefined;
}

function GroupMirrorKnob({
  nodeId,
  param: p,
  canExposeToGroup,
}: {
  nodeId: number;
  param: ParamDescriptor;
  canExposeToGroup: boolean;
}) {
  const sourceKind = useGraphStore((s) => mirrorSourceKind(s.nodes, p));
  return (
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
      kind={sourceKind}
      exposedToGroup={p.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

function GroupNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = portsByDirection(data, "in");
  const outputs = portsByDirection(data, "out");

  const renameGroup = useGraphStore((s) => s.renameGroup);
  const enterGroup = useGraphStore((s) => s.enterGroup);

  const [isEditingName, setIsEditingName] = useState(false);
  const [localName, setLocalName] = useState(data.name?.trim() || "Group");
  const inputRef = useRef<HTMLInputElement>(null);
  useNodeRenameRequest(nodeId, useCallback(() => setIsEditingName(true), []));

  useEffect(() => {
    if (!isEditingName) setLocalName(data.name?.trim() || "Group");
  }, [data.name, isEditingName]);

  useEffect(() => {
    if (isEditingName) inputRef.current?.select();
  }, [isEditingName]);

  function commitName() {
    setIsEditingName(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== data.name) void renameGroup(nodeId, trimmed);
    else setLocalName(data.name?.trim() || "Group");
  }

  return (
    <div className={`group-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="group-node__header node-box__header">
        {isEditingName ? (
          <input
            ref={inputRef}
            type="text"
            className="nodrag group-node__title-input"
            value={localName}
            onChange={(e) => setLocalName(e.target.value)}
            onBlur={commitName}
            onKeyDown={(e) => {
              if (e.key === "Enter") e.currentTarget.blur();
              if (e.key === "Escape") {
                setLocalName(data.name?.trim() || "Group");
                setIsEditingName(false);
              }
            }}
            onPointerDown={(e) => e.stopPropagation()}
          />
        ) : (
          <span
            className="truncate-fill group-node__title"
            onDoubleClick={(e) => {
              e.stopPropagation();
              setIsEditingName(true);
            }}
            title="Double-click to rename"
          >
            {localName}
          </span>
        )}
        {/* Overview panel: entering a group navigates the MAIN canvas into
            that scope — a canvas the Overview isn't even necessarily
            showing, and navigation isn't this panel's job anyway (that's
            what Reveal in Graph, just below, is for). Hidden rather than
            wired to some Overview-local notion of "enter," which doesn't
            exist — see the design's own "Enter Group ... hidden" row. */}
        {!isOverview && (
          <button
            type="button"
            onClick={() => enterGroup(nodeId)}
            className={chipButtonClass("neutral", "group-node__enter-button")}
            title="Enter this group to edit its inner nodes"
          >
            Enter ▸
          </button>
        )}
        {/* GroupNode predates NodeTitle (DeviceNode.tsx) and keeps its own
            bespoke title markup above, so it renders RevealButton directly
            rather than inheriting it — see that button's own comment. */}
        {isOverview && <RevealButton nodeId={nodeId} />}
      </div>

      <div className="group-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      {/* Node grouping: a Group's own params list contains only mirrored
          copies of a member's param the user exposed via the "grp" button
          (ParamKnob, DeviceNode.tsx) — no filter needed, unlike DeviceNode's
          macro strip. canExposeToGroup here is what lets a NESTED group's
          own mirrored knob be re-exposed one level further up.
          mappedControlPort is threaded through too — a mirror can be its
          OWN modulation target (a Control edge wired straight onto the
          Group's own knob), independent of whether the real source is
          also mapped; GraphModel::resolveModulationTarget chases either
          one through to the real (node, param) pair. */}
      {data.params.length > 0 && (
        <div className="group-node__params node-box__params">
          {data.params.map((p) => (
            <GroupMirrorKnob key={p.id} nodeId={nodeId} param={p} canExposeToGroup={data.parentGroupId !== 0} />
          ))}
        </div>
      )}
    </div>
  );
}

export const GroupNode = memo(GroupNodeImpl);
