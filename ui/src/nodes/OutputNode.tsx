/**
 * Output node with a compact L/R meter.
 * Backend Scale and Ballistics params are ignored here.
 * Reads the level tap on its input edge.
 * Its own processor has nothing to read.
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
