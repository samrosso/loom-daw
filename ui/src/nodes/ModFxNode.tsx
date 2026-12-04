/**
 * Phaser, Flanger and Chorus: the generic device layout plus one dependent
 * row. Rate is two params server-side, a Hz knob and a tempo-synced beat
 * length, shown in one slot that swaps with Sync, the same swap as
 * NoiseNode.tsx and LfoNode.tsx. Everything else is a plain ParamKnob.
 *
 * Param ids are PhaserProcessor.h's / FlangerProcessor.h's /
 * ChorusProcessor.h's constexpr ids, hand-synced (no shared schema, see
 * AGENTS.md's ui/src/types.ts gotcha). Phaser and Flanger put Sync at 1,
 * the Hz Rate at 2 and the synced Rate at 3, then the rest in display
 * order. Chorus kept its M11 ids 1..4 (Rate, Depth, Feedback, Mix) and
 * appended Sync, synced Rate, Delay and Stereo as 5..8, so its layout names
 * the ids and the knob order explicitly. A Chorus migrated from an old
 * project lists its params in that saved order, which `order` also fixes.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow, SyncLengthRow } from "@/nodes/DeviceNode";
import type { ParamDescriptor, PortDescriptor } from "@/types";

interface ModFxLayout {
  title: string;
  sync: number;
  rateHz: number;
  rateBeats: number;
  /** Knob order after the Rate slot. Unlisted params follow in descriptor order. */
  order?: number[];
}

const SIBLING_IDS = { sync: 1, rateHz: 2, rateBeats: 3 };

const LAYOUTS: Record<string, ModFxLayout> = {
  phaser: { title: "Phaser", ...SIBLING_IDS },
  flanger: { title: "Flanger", ...SIBLING_IDS },
  // Depth 2, Delay 7, Feedback 3, Stereo 8, Mix 4: Flanger's order.
  chorus: { title: "Chorus", sync: 5, rateHz: 1, rateBeats: 6, order: [2, 7, 3, 8, 4] },
};

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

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
        {knob(byId(layout.sync))}
        {synced
          ? rateParam && <SyncLengthRow nodeId={nodeId} param={rateParam} canExposeToGroup={canExposeToGroup} />
          : knob(rateParam)}
        {rest.map((p) => knob(p))}
      </div>
    </div>
  );
}

export const ModFxNode = memo(ModFxNodeImpl);
