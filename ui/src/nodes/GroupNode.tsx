/**
 * Collapsed Group box. Its ports are real descriptor ports.
 * Title renames on double-click, "Enter ▸" navigates.
 * A body double-click would conflict, so none.
 */
import { memo, useCallback, useState } from "react";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RenameInput } from "@/lib/RenameInput";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { ParamKnob, PortRow, RevealButton, useNodeRenameRequest } from "@/nodes/DeviceNode";
import { useIsOverview } from "@/OverviewContext";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

// Beats params whose names read as Hz or ms.
const BEATS_SOURCES = new Set([
  "lfo:4",
  "curveLfo:3",
  "curveLfo:8",
  "curveLfo:9",
  "noiseModulator:3",
  "chorus:6",
  "phaser:3",
  "flanger:3",
  "midiClock:3",
]);

// Mirror knobs sit on "group", so kind lookups miss.
// Follows mirrors to the real "kind:paramId".
// Returns a primitive, safe as a zustand selector.
function mirrorSource(nodes: LoomNode[], param: ParamDescriptor): string | undefined {
  let nodeId = param.groupExposedFromNode;
  let paramId = param.groupExposedFromParam;
  for (let depth = 0; depth < 32 && nodeId !== undefined; depth++) {
    const node = nodes.find((n) => Number(n.id) === nodeId);
    if (!node) return undefined;
    if (node.data.kind !== "group") return `${node.data.kind}:${paramId}`;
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
  const source = useGraphStore((s) => mirrorSource(s.nodes, p));
  const sourceKind = source?.split(":")[0];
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
      quantized={p.quantized}
      logarithmic={p.logarithmic}
      mappedControlPort={p.mappedControlPort}
      kind={sourceKind}
      format={source !== undefined && BEATS_SOURCES.has(source) ? "beats" : undefined}
      exposedToGroup={p.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

function GroupNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  const renameGroup = useGraphStore((s) => s.renameGroup);
  const enterGroup = useGraphStore((s) => s.enterGroup);

  const [isEditingName, setIsEditingName] = useState(false);
  const shownName = data.name?.trim() || "Group";
  useNodeRenameRequest(nodeId, useCallback(() => setIsEditingName(true), []));

  function finishRename(value: string | null) {
    setIsEditingName(false);
    const trimmed = value?.trim();
    if (trimmed && trimmed !== data.name) void renameGroup(nodeId, trimmed);
  }

  return (
    <div className={`group-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="group-node__header node-box__header">
        {isEditingName ? (
          <RenameInput className="group-node__title-input" initial={shownName} onDone={finishRename} />
        ) : (
          <span
            className="truncate-fill group-node__title"
            onDoubleClick={(e) => {
              e.stopPropagation();
              setIsEditingName(true);
            }}
            title="Double-click to rename"
          >
            {shownName}
          </span>
        )}
        {/* Entering navigates the main canvas; hidden here. */}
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
        {/* Own title markup, so RevealButton goes here. */}
        {isOverview && <RevealButton nodeId={nodeId} />}
      </div>

      <div className="group-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      {/* Params are only exposed mirrors, so no filter.
          Mirrors can be modulation targets themselves. */}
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
