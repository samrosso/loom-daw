/**
 * 3-Band Splitter node: one strip per band.
 * Meters read the edge tap on each output port.
 * Param ids are hand-synced with BandSplitterProcessor.h.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, edgeChannelSource } from "@/nodes/meterShared";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const LOW_MID_FREQ_PARAM_ID = 1;
const MID_HIGH_FREQ_PARAM_ID = 2;
const SLOPE_PARAM_ID = 3;
const LOW_GAIN_PARAM_ID = 4;
const MID_GAIN_PARAM_ID = 5;
const HIGH_GAIN_PARAM_ID = 6;

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Isolated so meter ticks render nothing.
// Reads the edge leaving this band's output port.
function BandOutputMeter({ nodeId, portId }: { nodeId: number; portId: number }) {
  const edges = useGraphStore((s) => s.edges);
  const edge = edges.find((e) => e.source === String(nodeId) && e.sourceHandle === String(portId));
  const edgeId = edge === undefined ? undefined : Number(edge.id);

  return (
    <ChannelDbMeter
      source={edgeChannelSource(edgeId)}
      disabledTitle={edgeId === undefined ? "No output connected" : undefined}
    />
  );
}

function BandSplitterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const [lowPort, midPort, highPort] = outputs;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const lowMidFreqParam = byId(LOW_MID_FREQ_PARAM_ID);
  const midHighFreqParam = byId(MID_HIGH_FREQ_PARAM_ID);
  const slopeParam = byId(SLOPE_PARAM_ID);
  const lowGainParam = byId(LOW_GAIN_PARAM_ID);
  const midGainParam = byId(MID_GAIN_PARAM_ID);
  const highGainParam = byId(HIGH_GAIN_PARAM_ID);

  const paramKnobProps = (p: ParamDescriptor) => ({
    nodeId,
    paramId: p.id,
    name: p.name,
    value: p.value,
    rangeStart: p.rangeStart,
    rangeEnd: p.rangeEnd,
    resetValue: p.resetValue,
    stepped: p.stepped,
    logarithmic: p.logarithmic,
    mappedControlPort: p.mappedControlPort,
    kind: "bandsplitter",
    exposedToGroup: p.exposedToGroup,
    canExposeToGroup: data.parentGroupId !== 0,
  });

  const bands: { port: PortDescriptor | undefined; gainParam: ParamDescriptor | undefined }[] = [
    { port: lowPort, gainParam: lowGainParam },
    { port: midPort, gainParam: midGainParam },
    { port: highPort, gainParam: highGainParam },
  ];

  return (
    <div className={`band-splitter-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="band-splitter-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="3-Band Splitter" />
      </div>

      <div className="band-splitter-node__ports">
        {inputs.map((p) => (
          <PortRow key={p.id} port={p} id={String(p.id)} />
        ))}
      </div>

      <div className="band-splitter-node__params node-box__params">
        {lowMidFreqParam && <ParamKnob {...paramKnobProps(lowMidFreqParam)} />}
        {midHighFreqParam && <ParamKnob {...paramKnobProps(midHighFreqParam)} />}
        {slopeParam && <ParamKnob {...paramKnobProps(slopeParam)} />}
      </div>

      <div className="band-splitter-node__bands node-list">
        {bands.map(
          ({ port, gainParam }) =>
            port && (
              <div key={port.id}>
                <PortRow port={port} id={String(port.id)} />
                {/* One line per band: gain knob and meter. */}
                <div className="node-list__inset">
                  {gainParam ? (
                    <ParamKnob
                      {...paramKnobProps(gainParam)}
                      layout="row"
                      trail={<BandOutputMeter nodeId={nodeId} portId={port.id} />}
                    />
                  ) : (
                    <BandOutputMeter nodeId={nodeId} portId={port.id} />
                  )}
                </div>
              </div>
            )
        )}
      </div>
    </div>
  );
}

export const BandSplitterNode = memo(BandSplitterNodeImpl);
