/**
 * The Drum Kit node (Source/Nodes/DrumKitProcessor.h): 16 sample pads on
 * MIDI notes 36..51, mixed to one stereo Audio Out, any pad switchable to
 * its own port. Bespoke rather than DeviceNode: all 208 pad params are
 * unexposed on purpose, and this component shows one pad at a time.
 *
 * Top to bottom: header, ports, the 4 by 4 pad grid (pad 1 bottom left, the
 * layout of a pad controller), then the selected pad's editor: its waveform
 * with draggable Start and End markers, its knobs, and its Mode, Reverse,
 * Choke and Output chips.
 *
 * A pad press selects it and auditions it through the real node at velocity
 * 100 (Enter and Space too), so the user hears the pad's whole chain. A
 * Samples-browser file dropped on a pad loads there. Right-click: Load
 * (the Sampler's SamplePicker, anchored on the pad), Rename, Clear. The
 * selected pad is view state only, never persisted.
 *
 * Hit flashes and the waveform playhead read the drumKitPads live channel
 * and are painted on the live overlay, so a hit never re-renders React.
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
import { NodeTitle, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { pitchName } from "@/nodes/pianoRollShared";
import { SamplePickerContent } from "@/nodes/SamplePicker";
import { chipButtonClass } from "@/lib/buttonStyles";
import { Select, type SelectOption } from "@/lib/Select";
import { DRAG_SAMPLE_PATH_MIME_TYPE } from "@/Palette";
import * as Menu from "@/ContextMenu";
import { liveStore } from "@/live/liveStore";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import { VizCanvas } from "@/lib/viz/VizCanvas";
import { vizMarker, vizShade, vizWaveform, vizZeroLine } from "@/lib/viz/vizDraw";
import { VIZ_HEIGHT, VIZ_WAVE_BUCKETS } from "@/lib/viz/vizStyle";
import type { ParamFormat } from "@/lib/paramFormat";
import type { DrumPadInfo, ParamDescriptor, PortDescriptor, SampleWaveformWindow } from "@/types";

// Source/Nodes/DrumKitProcessor.h's own ids, hand-synced (AGENTS.md gotcha 8).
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

const KNOBS: { local: number; label: string; format: ParamFormat }[] = [
  { local: PAD_LOCAL.gain, label: "Gain", format: "dbSilentAtMin" },
  { local: PAD_LOCAL.pan, label: "Pan", format: "pan" },
  { local: PAD_LOCAL.tune, label: "Tune", format: "semitones" },
  { local: PAD_LOCAL.velocity, label: "Velocity", format: "percent" },
  { local: PAD_LOCAL.attack, label: "Attack", format: "ms" },
  { local: PAD_LOCAL.decay, label: "Decay", format: "msOffAtMax" },
  { local: PAD_LOCAL.release, label: "Release", format: "ms" },
];

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

function emptyPad(index: number): DrumPadInfo {
  return { index, name: `Pad ${index + 1}`, customName: "", path: "", fileName: "", missing: false };
}

// A wrap point after each _ - . so "Kick_Deep_808" breaks between words.
// The CSS still breaks anywhere when one part alone is too wide.
function breakableName(name: string): ReactNode[] {
  return name.split(/(?<=[_\-.])/).flatMap((part, i) => (i === 0 ? [part] : [<wbr key={i} />, part]));
}

function hasSampleDrag(e: DragEvent): boolean {
  return Array.from(e.dataTransfer.types).includes(DRAG_SAMPLE_PATH_MIME_TYPE);
}

// --- Pad grid ----------------------------------------------------------------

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
    // Space on a focused pad auditions it; Canvas.tsx's window-level Space
    // would also toggle the transport.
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
    // Must sit inside the source's effectAllowed (FileBrowser.tsx: "move"),
    // or the browser refuses the drop and onDrop never fires.
    e.dataTransfer.dropEffect = "move";
    setDragOver(true);
  };
  const onDrop = (e: DragEvent<HTMLButtonElement>) => {
    setDragOver(false);
    const path = e.dataTransfer.getData(DRAG_SAMPLE_PATH_MIME_TYPE);
    if (!path) return;
    // Stops the canvas from also creating a Sampler node at the drop point.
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
                {onPort && <span className="drum-kit-node__pad-port" title="On its own output port" />}
              </span>
            </button>
          </Popover.Anchor>
        </Menu.Trigger>
        <Menu.Content
          onCloseAutoFocus={(e) => {
            // Focus going back to the pad would dismiss the picker it opens.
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
  const [text, setText] = useState(pad.customName || pad.name);
  const done = useRef(false);

  const commit = () => {
    if (done.current) return;
    done.current = true;
    if (text.trim() !== pad.name) void useGraphStore.getState().renameDrumPad(nodeId, pad.index, text);
    onDone();
  };

  return (
    <input
      autoFocus
      className="nodrag field-input drum-kit-node__pad-rename"
      value={text}
      onChange={(e) => setText(e.target.value)}
      onPointerDown={(e) => e.stopPropagation()}
      onKeyDown={(e) => {
        e.stopPropagation();
        if (e.key === "Enter") commit();
        if (e.key === "Escape") {
          done.current = true;
          onDone();
        }
      }}
      onKeyUp={(e) => e.stopPropagation()}
      onBlur={commit}
    />
  );
}

// One overlay slot for all 16 pads: a hit flashes its pad in the audio cyan,
// brighter for a harder hit, fading over FLASH_MS.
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
    },
    []
  );
}

// --- Selected pad editor -----------------------------------------------------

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
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  const [waveform, setWaveform] = useState<SampleWaveformWindow | "error" | null>(null);
  const [dragValue, setDragValue] = useState<{ which: "start" | "end"; value: number } | null>(null);
  const canvasRef = useRef<HTMLCanvasElement>(null);

  useEffect(() => {
    let cancelled = false;
    setWaveform(null);
    void getSampleWaveformWindow(path, 0, 0, VIZ_WAVE_BUCKETS).then((wf) => {
      if (!cancelled) setWaveform(wf.ok ? wf : "error");
    });
    return () => {
      cancelled = true;
    };
  }, [path, getSampleWaveformWindow]);

  // The waveform playhead: the selected pad's newest voice, -1 when silent.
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
    return (
      <div className="waveform-placeholder drum-kit-node__waveform" style={{ height: WAVEFORM_HEIGHT + 2 }}>
        {waveform === null ? "Loading waveform…" : "Waveform unavailable"}
      </div>
    );
  }

  // Start and End are measured on the buffer that plays, so a reversed pad
  // shows its waveform reversed.
  const minPeaks = reversed ? [...waveform.minPeaks].reverse() : waveform.minPeaks;
  const maxPeaks = reversed ? [...waveform.maxPeaks].reverse() : waveform.maxPeaks;
  const startValue = dragValue?.which === "start" ? dragValue.value : (start?.value ?? 0);
  const endValue = dragValue?.which === "end" ? dragValue.value : (end?.value ?? 1);

  const fractionAt = (e: PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    return Math.min(1, Math.max(0, (e.clientX - rect.left) / rect.width));
  };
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
        // The part of the sample outside Start..End.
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

function PadEditor({ nodeId, pad, params }: { nodeId: number; pad: DrumPadInfo; params: ParamDescriptor[] }) {
  const param = (local: number) => params.find((p) => p.id === drumPadParamId(pad.index, local));
  const gate = (param(PAD_LOCAL.mode)?.value ?? 0) >= 0.5;
  const reversed = (param(PAD_LOCAL.reverse)?.value ?? 0) >= 0.5;
  const onPort = (param(PAD_LOCAL.output)?.value ?? 0) >= 0.5;
  const choke = param(PAD_LOCAL.choke);
  const mode = param(PAD_LOCAL.mode);

  return (
    <div className="drum-kit-node__editor node-box__params">
      <div className="drum-kit-node__editor-title">
        <span className="drum-kit-node__editor-name" title={pad.path || undefined}>
          {pad.name}
        </span>
        <span className="drum-kit-node__editor-note">{pitchName(FIRST_NOTE + pad.index)}</span>
      </div>

      {pad.path === "" ? (
        <div className="waveform-placeholder drum-kit-node__waveform" style={{ height: WAVEFORM_HEIGHT + 2 }}>
          Drop a sample on the pad
        </div>
      ) : pad.missing ? (
        <div className="waveform-placeholder drum-kit-node__waveform drum-kit-node__waveform--missing" style={{ height: WAVEFORM_HEIGHT + 2 }}>
          File not found
        </div>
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

      <div className="drum-kit-node__knobs">
        {KNOBS.filter((k) => k.local !== PAD_LOCAL.release || gate).map((k) => {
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
        })}
      </div>

      <div className="drum-kit-node__chips">
        {mode && (
          <button
            type="button"
            className={chipButtonClass(gate ? "selected" : "neutral")}
            title={gate ? "Gate: note-off starts the Release" : "Trigger: plays to the end, note-off ignored"}
            onClick={() => {
              const next = gate ? 0 : 1;
              useGraphStore.getState().setParamValueLive(nodeId, mode.id, next);
              void useGraphStore.getState().setParamValue(nodeId, mode.id, next);
            }}
          >
            {gate ? "Gate" : "Trigger"}
          </button>
        )}
        <button
          type="button"
          className={chipButtonClass(reversed ? "selected" : "neutral")}
          title="Play the sample backwards"
          onClick={() => void useGraphStore.getState().setDrumPadReverse(nodeId, pad.index, !reversed)}
        >
          Reverse
        </button>
        {choke && (
          <div className="drum-kit-node__choke" title="Choke group: a hit silences the other pads in its group">
            <span>Choke</span>
            <Select
              className="drum-kit-node__choke-select"
              options={CHOKE_OPTIONS}
              value={Math.round(choke.value)}
              onChange={(v) => {
                useGraphStore.getState().setParamValueLive(nodeId, choke.id, v);
                void useGraphStore.getState().setParamValue(nodeId, choke.id, v);
              }}
            />
          </div>
        )}
        <button
          type="button"
          className={chipButtonClass(onPort ? "selected" : "neutral")}
          title={onPort ? "On its own output port; click to send it back to the mix" : "In the main mix; click to give it its own output port"}
          onClick={() => void useGraphStore.getState().setDrumPadOutput(nodeId, pad.index, !onPort)}
        >
          {onPort ? "Port" : "Mix"}
        </button>
      </div>
    </div>
  );
}

// --- Node --------------------------------------------------------------------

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
  );
}

export const DrumKitNode = memo(DrumKitNodeImpl);
