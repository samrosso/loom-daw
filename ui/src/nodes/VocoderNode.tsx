/**
 * The Vocoder node: Carrier In (or a built-in Saw/Noise carrier) shaped by
 * the band envelopes of the Modulator input. See
 * Source/Nodes/VocoderProcessor.h.
 *
 * Bespoke rather than DeviceNode for the band display: one bar per active
 * band, the modulator's envelope in that band, painted on the live overlay
 * from the vocoderBands channel so a tick never re-renders React. Bars turn
 * grey while Freeze holds them (the audio blue reads as live signal). Pitch only drives the Saw carrier, so it is
 * shown only in Saw mode, the way GateNode.tsx hides Ratio outside
 * Expander mode.
 *
 * Param ids are VocoderProcessor.h's, hand-synced.
 */
import { memo, useEffect, useRef } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizBars } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { formatHz } from "@/lib/format";
import type { ParamDescriptor } from "@/types";

const CARRIER_PARAM_ID = 1;
const PITCH_PARAM_ID = 2;
const BANDS_PARAM_ID = 3;
const LOW_FREQ_PARAM_ID = 4;
const HIGH_FREQ_PARAM_ID = 5;
const WIDTH_PARAM_ID = 6;
const FORMANT_PARAM_ID = 7;
const ATTACK_PARAM_ID = 8;
const RELEASE_PARAM_ID = 9;
const SIBILANCE_PARAM_ID = 10;
const FREEZE_PARAM_ID = 11;
const MIX_PARAM_ID = 12;
const OUTPUT_GAIN_PARAM_ID = 13;

// VocoderProcessor::Carrier's declaration order.
const CARRIER_SAW = 1;

function BandBars({ nodeId, frozen }: { nodeId: number; frozen: boolean }) {
  const trackRef = useRef<HTMLCanvasElement>(null);
  const bands = () => liveStore.get("vocoderBands", nodeId);

  const { invalidate } = useLiveSlot({
    kind: "vocoder.bands",
    sources: [{ channel: "vocoderBands", key: nodeId }],
    parts: () => [trackRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      const levels = bands();
      if (box.w <= 0 || box.h <= 0 || !levels || levels.length === 0) return;
      vizBars(ctx, box, levels, frozen ? "bypass" : "audio");
    },
    debug: () => bands(),
  });

  // A Freeze toggle changes the colour without new band data.
  useEffect(() => invalidate(), [frozen, invalidate]);

  return (
    <VizCanvas
      ref={trackRef}
      height={VIZ_HEIGHT.preview}
      className="vocoder-node__bands"
      hoverLabels={false}
      deps={[]}
      // The bars are painted on the live overlay; the canvas is the well.
      draw={() => {}}
    />
  );
}

function VocoderNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const saw = Math.round(byId(CARRIER_PARAM_ID)?.value ?? 0) === CARRIER_SAW;
  const frozen = (byId(FREEZE_PARAM_ID)?.value ?? 0) >= 0.5;
  const lowHz = byId(LOW_FREQ_PARAM_ID)?.value ?? 100;
  const highHz = byId(HIGH_FREQ_PARAM_ID)?.value ?? 8000;

  const knob = (p: ParamDescriptor | undefined) =>
    p && (
      <ParamKnob
        key={p.id}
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
        kind="vocoder"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={data.parentGroupId !== 0}
      />
    );

  return (
    <div className={`vocoder-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Vocoder" />
      </div>

      <div className="node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="vocoder-node__display">
        <BandBars nodeId={nodeId} frozen={frozen} />
        <div className="vocoder-node__axis">
          <span>{formatHz(lowHz)}</span>
          <span>{frozen ? "Frozen" : ""}</span>
          <span>{formatHz(highHz)}</span>
        </div>
      </div>

      <div className="node-box__params">
        {knob(byId(CARRIER_PARAM_ID))}
        {saw && knob(byId(PITCH_PARAM_ID))}
        {knob(byId(BANDS_PARAM_ID))}
        {knob(byId(LOW_FREQ_PARAM_ID))}
        {knob(byId(HIGH_FREQ_PARAM_ID))}
        {knob(byId(WIDTH_PARAM_ID))}
        {knob(byId(FORMANT_PARAM_ID))}
        {knob(byId(ATTACK_PARAM_ID))}
        {knob(byId(RELEASE_PARAM_ID))}
        {knob(byId(SIBILANCE_PARAM_ID))}
        {knob(byId(FREEZE_PARAM_ID))}
        {knob(byId(MIX_PARAM_ID))}
        {knob(byId(OUTPUT_GAIN_PARAM_ID))}
      </div>
    </div>
  );
}

export const VocoderNode = memo(VocoderNodeImpl);
