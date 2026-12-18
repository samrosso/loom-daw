/**
 * Phaser, Flanger and Chorus nodes.
 * Rate swaps Hz knob and beat length on Sync.
 * Chorus appended ids 5..8, so it names `order`.
 * `order` also fixes migrated old projects.
 * Param ids are hand-synced with the processors.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamGroup, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import { ParamToggle } from "@/nodes/ParamChips";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor } from "@/types";

interface ModFxLayout {
  title: string;
  sync: number;
  rateHz: number;
  rateBeats: number;
  /** Knob order after Rate; unlisted follow. */
  order?: number[];
}

const SIBLING_IDS = { sync: 1, rateHz: 2, rateBeats: 3 };

// Shown with Rate under the Sync chip.
const LFO_PARAM_NAMES = new Set(["Depth", "Stereo"]);

const LAYOUTS: Record<string, ModFxLayout> = {
  phaser: { title: "Phaser", ...SIBLING_IDS },
  flanger: { title: "Flanger", ...SIBLING_IDS },
  // Flanger's order: Depth, Delay, Feedback, Stereo, Mix.
  chorus: { title: "Chorus", sync: 5, rateHz: 1, rateBeats: 6, order: [2, 7, 3, 8, 4] },
};

function ModFxNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const canExposeToGroup = data.parentGroupId !== 0;
  const layout = LAYOUTS[data.kind] ?? { title: data.kind, ...SIBLING_IDS };

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const synced = (byId(layout.sync)?.value ?? 0) >= 0.5;
  const rateParam = byId(synced ? layout.rateBeats : layout.rateHz);

  const knob = (param: ParamDescriptor | undefined) =>
    param && (
      <ParamKnob
        key={param.id}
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
        kind={data.kind}
        exposedToGroup={param.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );

  const rank = (paramId: number) => {
    const i = layout.order?.indexOf(paramId) ?? -1;
    return i < 0 ? Number.MAX_SAFE_INTEGER : i;
  };
  const rest = data.params
    .filter((p) => p.exposed && p.id !== layout.sync && p.id !== layout.rateHz && p.id !== layout.rateBeats)
    .sort((a, b) => rank(a.id) - rank(b.id));
  const isLfoParam = (p: ParamDescriptor) => LFO_PARAM_NAMES.has(p.name);
  const syncParam = byId(layout.sync);

  return (
    <div className={`device-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="device-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={layout.title} />
      </div>

      <div className="device-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="device-node__params node-box__params">
        <ParamGroup title="LFO" extra={syncParam && <ParamToggle nodeId={nodeId} param={syncParam} label="Sync" />}>
          {synced
            ? rateParam && <SyncLengthRow nodeId={nodeId} param={rateParam} canExposeToGroup={canExposeToGroup} />
            : knob(rateParam)}
          {rest.filter(isLfoParam).map((p) => knob(p))}
        </ParamGroup>
        <ParamGroup title="Sound">{rest.filter((p) => !isLfoParam(p)).map((p) => knob(p))}</ParamGroup>
      </div>
    </div>
  );
}

export const ModFxNode = memo(ModFxNodeImpl);
