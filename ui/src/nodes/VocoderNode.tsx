/**
 * Vocoder node on the tabbed shell, see nodes.css.
 * Bars paint on the overlay, grey while frozen.
 * Pitch drives only Saw, so greys out otherwise.
 * Param ids are hand-synced with VocoderProcessor.h.
 */
import { memo, useEffect, useRef, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamChips } from "@/nodes/ParamChips";
import { useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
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

// VocoderProcessor::Carrier order.
const CARRIER_SAW = 1;
const CARRIER_OPTIONS = [
  { label: "External", title: "Carrier In: any synth or sound" },
  { label: "Saw", title: "Built-in saw at Pitch" },
  { label: "Noise", title: "Built-in noise: whispered voice" },
] as const;

type TabId = "bands" | "voice" | "follow";

const TABS: readonly { id: TabId; label: string; title: string; params: readonly number[] }[] = [
  { id: "bands", label: "Bands", title: "Band count and frequency range", params: [BANDS_PARAM_ID, LOW_FREQ_PARAM_ID, HIGH_FREQ_PARAM_ID, WIDTH_PARAM_ID] },
  { id: "voice", label: "Voice", title: "Formant, sibilance and saw pitch", params: [FORMANT_PARAM_ID, SIBILANCE_PARAM_ID, PITCH_PARAM_ID] },
  { id: "follow", label: "Follow", title: "How bands track the modulator", params: [ATTACK_PARAM_ID, RELEASE_PARAM_ID, FREEZE_PARAM_ID] },
];
const TAB_PARAMS = TABS.map((t) => t.params);

// Session-only, like the other tabbed nodes.
const openTabs = new Map<number, TabId>();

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

  // Freeze recolours without new data.
  useEffect(() => invalidate(), [frozen, invalidate]);

  return (
    <VizCanvas
      ref={trackRef}
      height={VIZ_HEIGHT.preview}
      className="vocoder-node__bands"
      hoverLabels={false}
      deps={[]}
      // Bars paint on the overlay.
      draw={() => {}}
    />
  );
}

function VocoderNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const [tab, setTab] = useState<TabId>(() => openTabs.get(nodeId) ?? "bands");
  const chooseTab = (next: TabId) => {
    openTabs.set(nodeId, next);
    setTab(next);
  };
  const marks = useTabMarks(nodeId, data.params, TAB_PARAMS);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const saw = Math.round(byId(CARRIER_PARAM_ID)?.value ?? 0) === CARRIER_SAW;
  const frozen = (byId(FREEZE_PARAM_ID)?.value ?? 0) >= 0.5;
  const lowHz = byId(LOW_FREQ_PARAM_ID)?.value ?? 100;
  const highHz = byId(HIGH_FREQ_PARAM_ID)?.value ?? 8000;

  const carrierParam = byId(CARRIER_PARAM_ID);

  const knob = (p: ParamDescriptor | undefined, disabled = false) =>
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
        disabled={disabled}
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

      <div className="tabbed-node__body node-box__params">
        <div className="tabbed-node__side">
          {carrierParam && <ParamChips nodeId={nodeId} param={carrierParam} options={CARRIER_OPTIONS} look="segment-fill" />}
          <div>
            <BandBars nodeId={nodeId} frozen={frozen} />
            <div className="vocoder-node__axis">
              <span>{formatHz(lowHz)}</span>
              <span>{frozen ? "Frozen" : ""}</span>
              <span>{formatHz(highHz)}</span>
            </div>
          </div>
          <div className="param-grid tabbed-node__side-knobs">
            {knob(byId(MIX_PARAM_ID))}
            {knob(byId(OUTPUT_GAIN_PARAM_ID))}
          </div>
        </div>

        <div className="tabbed-node__main">
          <TabStrip size="node" tabs={TABS.map((t, i) => ({ ...t, mark: marks[i] }))} value={tab} onChange={chooseTab} />
          {/* Keyed so knob state never leaks between tabs. */}
          <div key={tab} className="tabbed-node__panel tabbed-node__panel--short param-grid" role="tabpanel">
            {tab === "bands" && (
              <>
                {knob(byId(BANDS_PARAM_ID))}
                {knob(byId(LOW_FREQ_PARAM_ID))}
                {knob(byId(HIGH_FREQ_PARAM_ID))}
                {knob(byId(WIDTH_PARAM_ID))}
              </>
            )}
            {tab === "voice" && (
              <>
                {knob(byId(FORMANT_PARAM_ID))}
                {knob(byId(SIBILANCE_PARAM_ID))}
                {knob(byId(PITCH_PARAM_ID), !saw)}
              </>
            )}
            {tab === "follow" && (
              <>
                {knob(byId(ATTACK_PARAM_ID))}
                {knob(byId(RELEASE_PARAM_ID))}
                {knob(byId(FREEZE_PARAM_ID))}
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}

export const VocoderNode = memo(VocoderNodeImpl);
