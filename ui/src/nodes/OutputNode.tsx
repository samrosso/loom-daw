/**
 * The Output node: the project's final audio destination. Bespoke (not
 * DeviceNode's generic path) so it can show the L/R AdvancedDbMeter
 * (ui/src/nodes/meterShared.tsx) in its compact form: gauges plus the MAX
 * peak and CLIP readouts only. No Scale/Ballistics selects, no Target line;
 * those stay Meter-node features. The backend still owns the Scale and
 * Ballistics params on this node; the UI ignores them and draws with their
 * defaults (-60 scale, PPM ballistics, NodeTraitsSupport.cpp).
 *
 * Sourced from the level tap on whichever edge feeds Output's one "Audio In"
 * port (same edge-tap lookup MeterNode.tsx uses). Output's own processor is
 * just AudioGraphIOProcessor(audioOutputNode), which has nothing to read.
 */
import { memo } from "react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { AdvancedDbMeter, edgeLevelSource } from "@/nodes/meterShared";
import type { NodeProps } from "@xyflow/react";

function OutputNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const inPort = data.ports.find((p) => p.direction === "in");
  const edgeId = useGraphStore((s) => {
    if (!inPort) return undefined;
    const edge = s.edges.find((e) => e.target === id && e.targetHandle === String(inPort.id));
    return edge === undefined ? undefined : Number(edge.id);
  });

  return (
    <div className={`output-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="output-node__header node-box__header">
        <NodeTitle nodeId={Number(id)} name={data.name} fallback="Output" />
      </div>
      <div className="output-node__ports">{inPort && <PortRow port={inPort} id={String(inPort.id)} />}</div>
      <div className="output-node__meter">
        <AdvancedDbMeter source={edgeLevelSource(edgeId)} scale="-60" ballistics="PPM" compact />
      </div>
    </div>
  );
}

export const OutputNode = memo(OutputNodeImpl);
