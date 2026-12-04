/**
 * The 3-Band Splitter node — bespoke component (not DeviceNode's generic
 * path), for the same reason MixerNode.tsx is: three independent output
 * bands (Low/Mid/High — Source/Nodes/BandSplitterProcessor.h) each need
 * their own port row, live dB meter, and per-band gain knob laid out as a
 * strip, instead of every port living in one column and every knob living
 * in a totally separate flat list (DeviceNode.tsx's generic layout).
 *
 * Each band's meter is a plain `ChannelDbMeter` (nodes/meterShared.tsx) —
 * the exact same component, math, and 30Hz refresh MixerNode.tsx's own
 * per-channel meters use, reading straight off the edge tap feeding that
 * band's OWN output port (GraphModel::getEdgeLevel/getEdgeRmsLevel via
 * LevelTapProcessor) rather than any bespoke metering path — same
 * edge-tap-lookup precedent MeterNode.tsx/MixerNode.tsx already establish,
 * just keyed off an output port (source/sourceHandle) instead of an input.
 *
 * Param ids below are Source/Nodes/BandSplitterProcessor.h's own constexpr
 * ids, hand-synced (no shared schema — see AGENTS.md's ui/src/types.ts
 * gotcha).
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

// Isolated component (same trick MeterNode.tsx/LevelEdge.tsx already use for
// their own edge id) whose meter draws straight from the live store, so the
// ~30Hz meter-update tick renders nothing. Reads the edge feeding OUT of this
// band's own output port — the mirror image of MeterNode.tsx's own input-
// side lookup, since a band's signal leaves this node rather than arriving.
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
                {/* One line per band, same as a Mixer channel: the gain knob
                    in row form, the band's output meter beside it. */}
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
