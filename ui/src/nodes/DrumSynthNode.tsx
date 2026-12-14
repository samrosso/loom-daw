/**
 * Drum Synth node on the tabbed shell.
 * The first tab is the current Type's knobs.
 * The waveform comes from renderDrumSynthPreview.
 */
import { memo, useEffect, useState, type CSSProperties, type ReactNode } from "react";
import type { NodeProps } from "@xyflow/react";
import * as bridge from "@/bridge";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { useNodeTab, useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { ParamChips } from "@/nodes/ParamChips";
import { DRUM_TYPES, PARAM, drumTypeOf, soundParamId } from "@/nodes/drumSynthShared";
import { Select } from "@/lib/Select";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { formatPitch } from "@/lib/format";
import type { ParamDescriptor } from "@/types";

const PREVIEW_COLUMNS = 512;
const PREVIEW_DEBOUNCE_MS = 40;
const AUDITION_VELOCITY = 1;
const HIT_FLASH_MS = 130;
const BLACK_KEYS = new Set([1, 3, 6, 8, 10]);
const TYPE_OPTIONS = DRUM_TYPES.map((t, i) => ({ value: i, label: t.name }));

type TabId = "sound" | "play" | "out";
const PLAY_PARAMS = [PARAM.root, PARAM.keyTrack, PARAM.tune, PARAM.bendRange, PARAM.listen, PARAM.voices, PARAM.chokeNote];
const OUT_PARAMS = [PARAM.level, PARAM.pan, PARAM.velocity];

interface Peaks {
  min: Float32Array;
  max: Float32Array;
  rms: Float32Array;
}

function Waveform({ nodeId, revision, onAudition }: { nodeId: number; revision: string; onAudition: () => void }) {
  const [peaks, setPeaks] = useState<Peaks | null>(null);

  useEffect(() => {
    let cancelled = false;
    const timer = window.setTimeout(async () => {
      const result = await bridge.renderDrumSynthPreview(nodeId, PREVIEW_COLUMNS);
      if (cancelled || !result) return;
      const n = Math.floor(result.peaks.length / 3);
      const next: Peaks = { min: new Float32Array(n), max: new Float32Array(n), rms: new Float32Array(n) };
      for (let i = 0; i < n; i++) {
        next.min[i] = result.peaks[i * 3];
        next.max[i] = result.peaks[i * 3 + 1];
        next.rms[i] = result.peaks[i * 3 + 2];
      }
      setPeaks(next);
    }, PREVIEW_DEBOUNCE_MS);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [nodeId, revision]);

  return (
    <div className="nodrag drum-synth-node__wave" title="Click to audition" onClick={onAudition}>
      <VizCanvas
        hoverLabels={false}
        deps={[peaks]}
        draw={({ ctx, box }) => {
          vizZeroLine(ctx, box, box.y + box.h / 2);
          if (peaks) vizWaveform(ctx, box, peaks.min, peaks.max, { rms: peaks.rms });
        }}
      />
    </div>
  );
}

// One octave up from Root. Listen Root greys the rest.
function KeyStrip({
  root,
  rootOnly,
  onPlay,
}: {
  root: number;
  rootOnly: boolean;
  onPlay: (note: number) => void;
}) {
  const [hit, setHit] = useState<number | null>(null);
  useEffect(() => {
    if (hit === null) return;
    const timer = window.setTimeout(() => setHit(null), HIT_FLASH_MS);
    return () => window.clearTimeout(timer);
  }, [hit]);

  const isBlack = (n: number) => BLACK_KEYS.has(((n % 12) + 12) % 12);
  const lo = root - (isBlack(root) ? 1 : 0);
  const hi = root + 12 + (isBlack(root + 12) ? 1 : 0);
  const whites: number[] = [];
  for (let n = lo; n <= hi; n++) if (!isBlack(n)) whites.push(n);
  const width = 100 / whites.length;

  const key = (n: number, black: boolean, left: number, w: number) => {
    const offset = n - root;
    const off = offset < 0 || offset > 12 || (rootOnly && offset !== 0);
    const cls = [
      "drum-synth-node__key",
      black ? "drum-synth-node__key--black" : "drum-synth-node__key--white",
      offset === 0 ? "drum-synth-node__key--root" : "",
      off ? "drum-synth-node__key--off" : "",
      hit === n ? "drum-synth-node__key--hit" : "",
    ]
      .filter(Boolean)
      .join(" ");
    return (
      <button
        key={n}
        type="button"
        className={cls}
        style={{ left: `${left}%`, width: black ? `${w}%` : `calc(${w}% - 1px)` }}
        title={formatPitch(n)}
        aria-label={formatPitch(n)}
        aria-disabled={off || undefined}
        onClick={() => {
          if (off) return;
          setHit(n);
          onPlay(n);
        }}
      />
    );
  };

  return (
    <>
      <div className="nodrag drum-synth-node__keys">
        {whites.map((n, i) => key(n, false, i * width, width))}
        {whites.flatMap((n, i) => (n < hi && isBlack(n + 1) ? [key(n + 1, true, (i + 1) * width - width * 0.3, width * 0.6)] : []))}
      </div>
      <div className="drum-synth-node__keys-label">
        <span>{formatPitch(root)}</span>
        <span>{rootOnly ? "Root only" : "Any note"}</span>
        <span>{formatPitch(root + 12)}</span>
      </div>
    </>
  );
}

function DrumSynthNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p) => p.direction === "in");
  const outputs = data.ports.filter((p) => p.direction === "out");
  const [tab, chooseTab] = useNodeTab<TabId>("drumSynth", nodeId, "sound");

  const type = drumTypeOf(data.params);
  const spec = DRUM_TYPES[type];
  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const valueOf = (paramId: number, fallback: number) => byId(paramId)?.value ?? fallback;
  const soundIds = Array.from({ length: spec.knobs }, (_, i) => soundParamId(type, i));
  const root = Math.round(valueOf(PARAM.root, spec.root));
  const rootOnly = valueOf(PARAM.listen, 1) >= 0.5;

  // Type picks move these defaults, so reset to the Type's.
  const resetOf = (p: ParamDescriptor) =>
    p.id === PARAM.root ? spec.root : p.id === PARAM.voices ? spec.voices : p.id === PARAM.keyTrack ? spec.keyTrack : undefined;
  const marks = useTabMarks(nodeId, data.params, [soundIds, PLAY_PARAMS, OUT_PARAMS], resetOf);

  const audition = (note: number) => void useGraphStore.getState().auditionDrumSynth(nodeId, note, AUDITION_VELOCITY);
  const chooseType = async (next: number) => {
    if (next === type) return;
    await useGraphStore.getState().setDrumSynthType(nodeId, next);
    audition(DRUM_TYPES[next].root);
  };

  const knob = (paramId: number) => {
    const p = byId(paramId);
    return (
      p && (
        <ParamKnob
          key={p.id}
          nodeId={nodeId}
          paramId={p.id}
          name={p.name}
          value={p.value}
          rangeStart={p.rangeStart}
          rangeEnd={p.rangeEnd}
          resetValue={resetOf(p) ?? p.resetValue}
          stepped={p.stepped}
          logarithmic={p.logarithmic}
          mappedControlPort={p.mappedControlPort}
          kind="drumSynth"
          exposedToGroup={p.exposedToGroup}
          canExposeToGroup={data.parentGroupId !== 0}
        />
      )
    );
  };
  const listen = byId(PARAM.listen);

  const panels: Record<TabId, ReactNode> = {
    sound: spec.order.map((local) => knob(soundParamId(type, local))),
    play: (
      <>
        {knob(PARAM.root)}
        {listen && <ParamChips nodeId={nodeId} param={listen} options={["Any", "Root"]} cell={2} />}
        {knob(PARAM.keyTrack)}
        {knob(PARAM.tune)}
        {knob(PARAM.bendRange)}
        {knob(PARAM.voices)}
        {knob(PARAM.chokeNote)}
      </>
    ),
    out: OUT_PARAMS.map(knob),
  };

  // Redraws the preview when its inputs move.
  const revision = [type, valueOf(PARAM.level, 0), ...soundIds.map((pid) => valueOf(pid, 0))].join(",");

  return (
    <div className={`drum-synth-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={spec.name} />
      </div>

      <div className="node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="tabbed-node__body node-box__params">
        <div className="tabbed-node__side">
          <ParamCell name="Type" span={2}>
            <Select options={TYPE_OPTIONS} value={type} onChange={(v) => void chooseType(v)} title="Drum Type" />
          </ParamCell>
          <div className="drum-synth-node__algo" title={spec.algorithm}>
            {spec.algorithm}
          </div>
          <Waveform nodeId={nodeId} revision={revision} onAudition={() => audition(root)} />
          <KeyStrip root={root} rootOnly={rootOnly} onPlay={audition} />
        </div>

        <div className="tabbed-node__main">
          <TabStrip
            size="node"
            tabs={[
              { id: "sound", label: spec.name, title: `${spec.name} sound`, mark: marks[0] },
              { id: "play", label: "Play", title: "Pitch and voices", mark: marks[1] },
              { id: "out", label: "Out", title: "Level, pan and velocity", mark: marks[2] },
            ]}
            value={tab}
            onChange={chooseTab}
          />
          {/* Keyed so knob state never leaks between tabs or Types. */}
          <div
            key={`${tab}:${type}`}
            className="tabbed-node__panel param-grid"
            role="tabpanel"
            style={tab === "sound" ? ({ "--param-cols": spec.cols } as CSSProperties) : undefined}
          >
            {panels[tab]}
          </div>
        </div>
      </div>
    </div>
  );
}

export const DrumSynthNode = memo(DrumSynthNodeImpl);
