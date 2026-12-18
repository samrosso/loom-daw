/**
 * Drum Kit node: 16 pads on MIDI notes 36..51.
 * Bespoke: pad params are unexposed on purpose.
 * Shows one selected pad's editor at a time.
 * Pad selection is view state, never persisted.
 * Hit flashes and playhead paint on the live overlay.
 */
import {
  memo,
  useEffect,
  useRef,
  useState,
  type DragEvent,
  type KeyboardEvent,
  type MutableRefObject,
  type PointerEvent,
  type ReactNode,
} from "react";
import { type NodeProps } from "@xyflow/react";
import * as Popover from "@radix-ui/react-popover";
import { useGraphStore, type LoomNode } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ParamSwitch } from "@/nodes/ParamChips";
import { useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { ChoiceChips } from "@/lib/ChoiceChips";
import { pitchName } from "@/nodes/pianoRollShared";
import { SamplePickerContent } from "@/nodes/SamplePicker";
import { RenameInput } from "@/lib/RenameInput";
import { Select, type SelectOption } from "@/lib/Select";
import { DRAG_SAMPLE_PATH_MIME_TYPE } from "@/Palette";
import * as Menu from "@/lib/ContextMenu";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizMarker, vizShade, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT } from "@/lib/viz/vizStyle";
import { pointerFraction, SampleWaveformStatus, useSampleWaveform, WaveformPlaceholder } from "@/lib/viz/SampleWaveform";
import type { ParamFormat } from "@/lib/paramFormat";
import { portsByDirection } from "@/lib/ports";
import type { DrumPadInfo, ParamDescriptor } from "@/types";

// Hand-synced with DrumKitProcessor.h, AGENTS.md gotcha 8.
const NUM_PADS = 16;
const FIRST_NOTE = 36;
const PAD_LOCAL = {
  gain: 1,
  pan: 2,
  tune: 3,
  start: 4,
  end: 5,
  attack: 6,
  decay: 7,
  release: 8,
  velocity: 9,
  mode: 10,
  reverse: 11,
  choke: 12,
  output: 13,
} as const;
export function drumPadParamId(pad: number, local: number): number {
  return 1000 + pad * 32 + local;
}

const AUDITION_VELOCITY = 100 / 127;
const FLASH_MS = 180;

// Pad 1 bottom left, pad 16 top right.
const GRID_ROWS = [
  [12, 13, 14, 15],
  [8, 9, 10, 11],
  [4, 5, 6, 7],
  [0, 1, 2, 3],
];

const CHOKE_OPTIONS: SelectOption[] = [
  { value: 0, label: "Off" },
  { value: 1, label: "1" },
  { value: 2, label: "2" },
  { value: 3, label: "3" },
  { value: 4, label: "4" },
];

const WAVEFORM_HEIGHT = VIZ_HEIGHT.preview;

type KnobSpec = { local: number; label: string; format: ParamFormat };

const SOUND_KNOBS: KnobSpec[] = [
  { local: PAD_LOCAL.gain, label: "Gain", format: "dbSilentAtMin" },
  { local: PAD_LOCAL.pan, label: "Pan", format: "pan" },
  { local: PAD_LOCAL.tune, label: "Tune", format: "semitones" },
  { local: PAD_LOCAL.velocity, label: "Velocity", format: "percent" },
];

const ENVELOPE_KNOBS: KnobSpec[] = [
  { local: PAD_LOCAL.attack, label: "Attack", format: "ms" },
  { local: PAD_LOCAL.decay, label: "Decay", format: "msOffAtMax" },
  { local: PAD_LOCAL.release, label: "Release", format: "ms" },
];

function emptyPad(index: number): DrumPadInfo {
  return { index, name: `Pad ${index + 1}`, customName: "", path: "", fileName: "", missing: false };
}

// Wrap points after underscores, hyphens and dots.
function breakableName(name: string): ReactNode[] {
  return name.split(/(?<=[_\-.])/).flatMap((part, i) => (i === 0 ? [part] : [<wbr key={i} />, part]));
}

function hasSampleDrag(e: DragEvent): boolean {
  return Array.from(e.dataTransfer.types).includes(DRAG_SAMPLE_PATH_MIME_TYPE);
}

// --- Pad grid ---

interface PadButtonProps {
  nodeId: number;
  pad: DrumPadInfo;
  selected: boolean;
  chokeGroup: number;
  onPort: boolean;
  renaming: boolean;
  buttonRef: (el: HTMLButtonElement | null) => void;
  onSelect: (pad: number) => void;
  onRename: (pad: number | null) => void;
}

function PadButtonImpl({ nodeId, pad, selected, chokeGroup, onPort, renaming, buttonRef, onSelect, onRename }: PadButtonProps) {
  const [dragOver, setDragOver] = useState(false);
  const [pickerOpen, setPickerOpen] = useState(false);
  const pickerRequested = useRef(false);
  const pressed = useRef(false);
  const empty = pad.path === "";

  const mapping = useGraphStore((s) =>
    s.midiMappings.find((m) => m.targetKind === "drumPad" && m.targetNodeId === nodeId && m.targetPortId === pad.index)
  );
  const learning = useGraphStore(
    (s) =>
      s.midiLearnState.active &&
      s.midiLearnState.targetKind === "drumPad" &&
      s.midiLearnState.targetNodeId === nodeId &&
      s.midiLearnState.targetPortId === pad.index
  );
  const toggleMidiLearn = () => {
    const graph = useGraphStore.getState();
    if (learning) void graph.cancelMidiLearn();
    else void graph.startMidiLearnForDrumPad(nodeId, pad.index);
  };

  const press = () => {
    onSelect(pad.index);
    pressed.current = true;
    void useGraphStore.getState().auditionDrumPad(nodeId, pad.index, AUDITION_VELOCITY, true);
  };
  const release = () => {
    if (!pressed.current) return;
    pressed.current = false;
    void useGraphStore.getState().auditionDrumPad(nodeId, pad.index, 0, false);
  };

  const onPointerDown = (e: PointerEvent<HTMLButtonElement>) => {
    if (e.button !== 0) return;
    press();
  };
  const onKeyDown = (e: KeyboardEvent<HTMLButtonElement>) => {
    if (e.key !== "Enter" && e.key !== " ") return;
    // Or Canvas.tsx's window Space toggles transport.
    e.preventDefault();
    e.stopPropagation();
    if (!e.repeat) press();
  };
  const onKeyUp = (e: KeyboardEvent<HTMLButtonElement>) => {
    if (e.key === "Enter" || e.key === " ") release();
  };

  const onDragOver = (e: DragEvent<HTMLButtonElement>) => {
    if (!hasSampleDrag(e)) return;
    e.preventDefault();
    e.stopPropagation();
    // Must match source effectAllowed "move", else drop fails.
    e.dataTransfer.dropEffect = "move";
    setDragOver(true);
  };
  const onDrop = (e: DragEvent<HTMLButtonElement>) => {
    setDragOver(false);
    const path = e.dataTransfer.getData(DRAG_SAMPLE_PATH_MIME_TYPE);
    if (!path) return;
    // Stops the canvas creating a Sampler node.
    e.preventDefault();
    e.stopPropagation();
    onSelect(pad.index);
    void useGraphStore.getState().loadDrumPadSample(nodeId, pad.index, path);
  };

  const className = [
    "nodrag drum-kit-node__pad",
    empty ? "drum-kit-node__pad--empty" : "",
    selected ? "drum-kit-node__pad--selected" : "",
    dragOver ? "drum-kit-node__pad--drop" : "",
    pad.missing ? "drum-kit-node__pad--missing" : "",
  ]
    .filter(Boolean)
    .join(" ");

  const title = pad.missing
    ? `${pad.name}: file not found (${pad.path})`
    : empty
      ? `${pad.name}: drop a sample here, or right-click > Load`
      : `${pad.name} (${pad.fileName})`;

  return (
    <Popover.Root open={pickerOpen} onOpenChange={setPickerOpen}>
      <Menu.Root>
        <Menu.Trigger asChild>
          <Popover.Anchor asChild>
            <button
              ref={buttonRef}
              type="button"
              className={className}
              title={title}
              onPointerDown={onPointerDown}
              onPointerUp={release}
              onPointerLeave={release}
              onKeyDown={onKeyDown}
              onKeyUp={onKeyUp}
              onDragOver={onDragOver}
              onDragLeave={() => setDragOver(false)}
              onDrop={onDrop}
            >
              {renaming ? (
                <PadRenameField nodeId={nodeId} pad={pad} onDone={() => onRename(null)} />
              ) : (
                <span className="drum-kit-node__pad-name">{breakableName(pad.name)}</span>
              )}
              <span className="drum-kit-node__pad-meta">
                <span>{pitchName(FIRST_NOTE + pad.index)}</span>
                {chokeGroup > 0 && <span className="drum-kit-node__pad-choke">G{chokeGroup}</span>}
                {learning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
                {!learning && mapping && <span className="drum-kit-node__pad-midi" title="Mapped to a MIDI controller" />}
                {onPort && <span className="drum-kit-node__pad-port" title="On its own output port" />}
              </span>
            </button>
          </Popover.Anchor>
        </Menu.Trigger>
        <Menu.Content
          onCloseAutoFocus={(e) => {
            // Refocusing the pad would dismiss the picker.
            if (!pickerRequested.current) return;
            pickerRequested.current = false;
            e.preventDefault();
          }}
        >
          <Menu.Item
            onSelect={() => {
              pickerRequested.current = true;
              onSelect(pad.index);
              setPickerOpen(true);
            }}
          >
            Load…
          </Menu.Item>
          <Menu.Item onSelect={() => onRename(pad.index)}>Rename</Menu.Item>
          <Menu.Separator />
          <Menu.Item onSelect={toggleMidiLearn}>{learning ? "Cancel MIDI Learn" : "MIDI Learn"}</Menu.Item>
          {mapping && (
            <Menu.Item onSelect={() => void useGraphStore.getState().removeMidiMapping(mapping.id)}>
              Remove Mapping
            </Menu.Item>
          )}
          <Menu.Separator />
          <Menu.Item
            danger
            disabled={empty && pad.customName === ""}
            onSelect={() => void useGraphStore.getState().clearDrumPad(nodeId, pad.index)}
          >
            Clear
          </Menu.Item>
        </Menu.Content>
      </Menu.Root>
      <SamplePickerContent
        samplePath={pad.path || undefined}
        onClose={() => setPickerOpen(false)}
        onPick={(path) => {
          setPickerOpen(false);
          void useGraphStore.getState().loadDrumPadSample(nodeId, pad.index, path);
        }}
        onBrowse={() => {
          setPickerOpen(false);
          void useGraphStore.getState().chooseDrumPadSample(nodeId, pad.index);
        }}
      />
    </Popover.Root>
  );
}
const PadButton = memo(PadButtonImpl);

function PadRenameField({ nodeId, pad, onDone }: { nodeId: number; pad: DrumPadInfo; onDone: () => void }) {
  return (
    <RenameInput
      className="field-input drum-kit-node__pad-rename"
      initial={pad.customName || pad.name}
      onDone={(value) => {
        if (value !== null && value.trim() !== pad.name) void useGraphStore.getState().renameDrumPad(nodeId, pad.index, value);
        onDone();
      }}
    />
  );
}

// One overlay slot flashes all pads on hits.
function usePadFlashes(nodeId: number, pads: MutableRefObject<(HTMLButtonElement | null)[]>) {
  const state = useRef({ counts: null as number[] | null, start: new Array<number>(NUM_PADS).fill(-1e9), vel: new Array<number>(NUM_PADS).fill(0) });
  const raf = useRef<number | null>(null);

  const slot = useLiveSlot({
    kind: "drumKit.flash",
    sources: [{ channel: "drumKitPads", key: nodeId }],
    parts: () => pads.current,
    onData() {
      const live = liveStore.get("drumKitPads", nodeId);
      if (!live) return;
      const s = state.current;
      if (s.counts !== null) {
        const now = performance.now();
        let any = false;
        for (let i = 0; i < NUM_PADS; i++) {
          if (live.triggers[i] !== s.counts[i]) {
            s.start[i] = now;
            s.vel[i] = live.velocities[i] ?? 1;
            any = true;
          }
        }
        if (any && raf.current === null) {
          const tick = () => {
            slot.invalidate();
            const t = performance.now();
            raf.current = s.start.some((st) => t - st < FLASH_MS) ? requestAnimationFrame(tick) : null;
          };
          raf.current = requestAnimationFrame(tick);
        }
      }
      s.counts = [...live.triggers];
    },
    draw(ctx, parts) {
      const s = state.current;
      const now = performance.now();
      ctx.fillStyle = PORT_COLORS.audio;
      parts.forEach((part, i) => {
        const age = now - s.start[i];
        if (part.w <= 0 || age >= FLASH_MS) return;
        const box = insideBorder(part);
        ctx.globalAlpha = (1 - age / FLASH_MS) * (0.2 + 0.45 * s.vel[i]);
        ctx.fillRect(box.x, box.y, box.w, box.h);
      });
      ctx.globalAlpha = 1;
    },
  });

  useEffect(
    () => () => {
      if (raf.current !== null) cancelAnimationFrame(raf.current);
      raf.current = null;
    },
    []
  );
}

// --- Selected pad editor ---

function PadWaveform({
  nodeId,
  pad,
  path,
  reversed,
  start,
  end,
}: {
  nodeId: number;
  pad: number;
  path: string;
  reversed: boolean;
  start: ParamDescriptor | undefined;
  end: ParamDescriptor | undefined;
}) {
  // Start/End refer to the played buffer, so reverse.
  const waveform = useSampleWaveform(path, reversed);
  const [dragValue, setDragValue] = useState<{ which: "start" | "end"; value: number } | null>(null);
  const canvasRef = useRef<HTMLCanvasElement>(null);

  // Newest voice playhead, -1 when silent.
  useLiveSlot({
    kind: "drumKit.playhead",
    sources: [{ channel: "drumKitPads", key: nodeId }],
    parts: () => [canvasRef.current],
    draw(ctx, [part]) {
      const box = insideBorder(part);
      const fraction = liveStore.get("drumKitPads", nodeId)?.positions[pad] ?? -1;
      if (fraction < 0 || box.w <= 0) return;
      vizMarker(ctx, box, box.x + Math.min(1, fraction) * box.w, { width: 1.5 });
    },
  });

  if (waveform === null || waveform === "error") {
    return <SampleWaveformStatus state={waveform} height={WAVEFORM_HEIGHT} className="drum-kit-node__waveform" />;
  }

  const { minPeaks, maxPeaks } = waveform;
  const startValue = dragValue?.which === "start" ? dragValue.value : (start?.value ?? 0);
  const endValue = dragValue?.which === "end" ? dragValue.value : (end?.value ?? 1);

  const fractionAt = (e: PointerEvent<HTMLCanvasElement>) => pointerFraction(e).x;
  const clampFor = (which: "start" | "end", v: number) =>
    which === "start" ? Math.min(v, endValue - 0.005) : Math.max(v, startValue + 0.005);

  const onPointerDown = (e: PointerEvent<HTMLCanvasElement>) => {
    if (e.button !== 0 || !start || !end) return;
    e.stopPropagation();
    const f = fractionAt(e);
    const which = Math.abs(f - startValue) <= Math.abs(f - endValue) ? "start" : "end";
    const value = clampFor(which, f);
    e.currentTarget.setPointerCapture(e.pointerId);
    setDragValue({ which, value });
    useGraphStore.getState().setParamValueLive(nodeId, (which === "start" ? start : end).id, value);
  };
  const onPointerMove = (e: PointerEvent<HTMLCanvasElement>) => {
    if (!dragValue || !start || !end) return;
    const value = clampFor(dragValue.which, fractionAt(e));
    setDragValue({ which: dragValue.which, value });
    useGraphStore.getState().setParamValueLive(nodeId, (dragValue.which === "start" ? start : end).id, value);
  };
  const onPointerUp = () => {
    if (!dragValue || !start || !end) return;
    void useGraphStore.getState().setParamValue(nodeId, (dragValue.which === "start" ? start : end).id, dragValue.value);
    setDragValue(null);
  };

  return (
    <VizCanvas
      ref={canvasRef}
      height={WAVEFORM_HEIGHT}
      hoverLabels={false}
      className="nodrag drum-kit-node__waveform"
      deps={[minPeaks, maxPeaks, startValue, endValue]}
      draw={({ ctx, box }) => {
        const sx = box.x + startValue * box.w;
        const ex = box.x + endValue * box.w;
        vizZeroLine(ctx, box, box.y + box.h / 2);
        vizWaveform(ctx, box, minPeaks, maxPeaks);
        // Outside Start..End.
        vizShade(ctx, box, box.x, sx);
        vizShade(ctx, box, ex, box.x + box.w);
        vizMarker(ctx, box, sx, { soft: dragValue?.which !== "start" });
        vizMarker(ctx, box, ex, { soft: dragValue?.which !== "end" });
      }}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={onPointerUp}
      onPointerCancel={onPointerUp}
    />
  );
}

type PadTabId = "sound" | "env" | "play";

// Per node, so switching pads keeps the tab.
const openPadTabs = new Map<number, PadTabId>();

function PadEditor({ nodeId, pad, params }: { nodeId: number; pad: DrumPadInfo; params: ParamDescriptor[] }) {
  const param = (local: number) => params.find((p) => p.id === drumPadParamId(pad.index, local));
  const gate = (param(PAD_LOCAL.mode)?.value ?? 0) >= 0.5;
  const reverse = param(PAD_LOCAL.reverse);
  const reversed = (reverse?.value ?? 0) >= 0.5;
  const onPort = (param(PAD_LOCAL.output)?.value ?? 0) >= 0.5;
  const choke = param(PAD_LOCAL.choke);
  const mode = param(PAD_LOCAL.mode);
  const [tab, setTab] = useState<PadTabId>(() => openPadTabs.get(nodeId) ?? "sound");
  const chooseTab = (next: PadTabId) => {
    openPadTabs.set(nodeId, next);
    setTab(next);
  };
  const ids = (locals: readonly number[]) => locals.map((l) => drumPadParamId(pad.index, l));
  const marks = useTabMarks(nodeId, params, [
    ids(SOUND_KNOBS.map((k) => k.local)),
    ids([PAD_LOCAL.mode, ...ENVELOPE_KNOBS.map((k) => k.local)]),
    ids([PAD_LOCAL.reverse, PAD_LOCAL.choke, PAD_LOCAL.output]),
  ]);
  const knob = (k: KnobSpec) => {
    const p = param(k.local);
    if (!p) return null;
    return (
      <ParamKnob
        key={`${pad.index}-${k.local}`}
        nodeId={nodeId}
        paramId={p.id}
        name={k.label}
        value={p.value}
        rangeStart={p.rangeStart}
        rangeEnd={p.rangeEnd}
        resetValue={p.resetValue}
        stepped={false}
        logarithmic={p.logarithmic}
        mappedControlPort={p.mappedControlPort}
        format={k.format}
        kind="drumKit"
      />
    );
  };

  return (
    <div className="drum-kit-node__editor node-box__params">
      <div className="drum-kit-node__editor-title">
        <span className="drum-kit-node__editor-name" title={pad.path || undefined}>
          {pad.name}
        </span>
        <span className="drum-kit-node__editor-note">{pitchName(FIRST_NOTE + pad.index)}</span>
      </div>

      {pad.path === "" ? (
        <WaveformPlaceholder height={WAVEFORM_HEIGHT} className="drum-kit-node__waveform">
          Drop a sample on the pad
        </WaveformPlaceholder>
      ) : pad.missing ? (
        <WaveformPlaceholder height={WAVEFORM_HEIGHT} className="drum-kit-node__waveform drum-kit-node__waveform--missing">
          File not found
        </WaveformPlaceholder>
      ) : (
        <PadWaveform
          nodeId={nodeId}
          pad={pad.index}
          path={pad.path}
          reversed={reversed}
          start={param(PAD_LOCAL.start)}
          end={param(PAD_LOCAL.end)}
        />
      )}

      <TabStrip
        size="node"
        tabs={[
          { id: "sound", label: "Sound", title: "Gain, pan, tune and velocity", mark: marks[0] },
          { id: "env", label: "Env", title: "Pad envelope", mark: marks[1] },
          { id: "play", label: "Playback", title: "Reverse, choke and output", mark: marks[2] },
        ]}
        value={tab}
        onChange={chooseTab}
      />
      <div key={`${tab}:${pad.index}`} className="tabbed-node__panel tabbed-node__panel--short param-grid" role="tabpanel">
        {tab === "sound" && SOUND_KNOBS.map(knob)}
        {tab === "env" && (
          <>
            {mode && (
              <ParamSwitch
                nodeId={nodeId}
                param={mode}
                name="Gate"
                title={gate ? "Gate: note-off starts the Release" : "Off: plays to the end, note-off ignored"}
              />
            )}
            {ENVELOPE_KNOBS.map((k) => (k.local === PAD_LOCAL.release && !gate ? null : knob(k)))}
          </>
        )}
        {tab === "play" && (
          <>
            {reverse && (
              <ParamSwitch
                nodeId={nodeId}
                param={reverse}
                name="Reverse"
                title="Play the sample backwards"
                onToggle={() => void useGraphStore.getState().setDrumPadReverse(nodeId, pad.index, !reversed)}
              />
            )}
            {choke && (
              <ParamCell name="Choke" title="Choke group: a hit silences the other pads in its group">
                <Select
                  options={CHOKE_OPTIONS}
                  value={Math.round(choke.value)}
                  onChange={(v) => void commitParam(nodeId, choke.id, v)}
                />
              </ParamCell>
            )}
            <ParamCell name="Output" span={2}>
              <ChoiceChips
                options={[
                  { value: 0, label: "Mix", title: "In the main mix" },
                  { value: 1, label: "Own Port", title: "On its own output port" },
                ]}
                value={onPort ? 1 : 0}
                onChange={(v) => void useGraphStore.getState().setDrumPadOutput(nodeId, pad.index, v === 1)}
                look="segment-fill"
                label="Output"
              />
            </ParamCell>
          </>
        )}
      </div>
    </div>
  );
}

// --- Node ---

function DrumKitNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const pads = Array.from({ length: NUM_PADS }, (_, i) => data.drumPads?.[i] ?? emptyPad(i));

  const [selectedPad, setSelectedPad] = useState(0);
  const [renamingPad, setRenamingPad] = useState<number | null>(null);
  const padRefs = useRef<(HTMLButtonElement | null)[]>(new Array(NUM_PADS).fill(null));
  usePadFlashes(nodeId, padRefs);

  const paramValue = (pad: number, local: number) =>
    data.params.find((p) => p.id === drumPadParamId(pad, local))?.value ?? 0;

  return (
    <div className={`drum-kit-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="drum-kit-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Drum Kit" className="drum-kit-node__title" />
      </div>

      <div className="drum-kit-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="drum-kit-node__body">
        <div className="drum-kit-node__grid">
          {GRID_ROWS.flat().map((i) => (
            <PadButton
              key={i}
              nodeId={nodeId}
              pad={pads[i]}
              selected={i === selectedPad}
              chokeGroup={Math.round(paramValue(i, PAD_LOCAL.choke))}
              onPort={paramValue(i, PAD_LOCAL.output) >= 0.5}
              renaming={renamingPad === i}
              buttonRef={(el) => {
                padRefs.current[i] = el;
              }}
              onSelect={setSelectedPad}
              onRename={setRenamingPad}
            />
          ))}
        </div>

        <PadEditor nodeId={nodeId} pad={pads[selectedPad]} params={data.params} />
      </div>
    </div>
  );
}

export const DrumKitNode = memo(DrumKitNodeImpl);
