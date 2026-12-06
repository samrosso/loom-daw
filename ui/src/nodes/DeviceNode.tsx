/**
 * Generic node for plain ports+params kinds.
 * Data-driven from the NodeDescriptor.
 * Registered per kind in Canvas.tsx nodeTypes.
 * Bespoke nodes still share ParamKnob and PortRow.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { Handle, Position, useNodeId, type NodeProps } from "@xyflow/react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import * as RadixPopover from "@radix-ui/react-popover";
import { DismissiblePopoverContent } from "@/lib/DismissiblePopoverContent";
import { useShallow } from "zustand/react/shallow";
import { useGraphStore, edgesTargeting, isParamAutomated, midiMappingsForParam, modulationSpan, type LoomNode } from "@/store";
import { Knob, KnobValueText, useNumericValueEdit } from "@/lib/knob/Knob";
import { Switch } from "@/lib/Switch";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { Select, type SelectOption } from "@/lib/Select";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import { PORT_COLORS } from "@/lib/portColors";
import { chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import { formatParamValue, paramEditScale, paramFormatFor, type ParamFormat } from "@/lib/paramFormat";
import { formatPercent } from "@/lib/format";
import { liveStore } from "@/live/liveStore";
import { useLiveEffect, useLiveValue } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn } from "@/live/overlay/slotStyle";
import type { ParamDescriptor, PortDescriptor } from "@/types";
import {
  FEEL_LABELS as ARP_FEEL_LABELS,
  MODE_LABELS as ARP_MODE_LABELS,
  OCTAVE_LABELS as ARP_OCTAVE_LABELS,
  RATE_LABELS as ARP_RATE_LABELS,
} from "@/nodes/arpeggiatorShared";
import { OP_LABELS as MATH_OP_LABELS } from "@/nodes/mathShared";
import { SOURCE_LABELS as GRANULAR_SOURCE_LABELS, WINDOW_LABELS as GRANULAR_WINDOW_LABELS } from "@/nodes/granularShared";
import { RANGE_LABELS as PITCH_TRACKER_RANGE_LABELS } from "@/nodes/pitchTrackerShared";
import { MODE_LABELS as SATURATION_MODE_LABELS } from "@/nodes/saturationShared";
import { DEGREE_LABELS as SCALE_FIT_DEGREE_LABELS, SCALE_LABELS as SCALE_FIT_SCALE_LABELS, SNAP_LABELS as SCALE_FIT_SNAP_LABELS } from "@/nodes/scaleFitShared";

const KIND_LABELS: Record<string, string> = {
  gain: "Gain",
  pan: "Pan",
  // Bespoke-rendered kinds are absent: never read here.
  pitchShifter: "Pitch Shifter",
  reverb: "Reverb",
  stereoutility: "Stereo Utility",
  // Entries for bespoke nodes only serve shared ParamKnob.
  noiseModulator: "Noise",
  scaleFit: "Scale Fit",
  midiTranspose: "MIDI Transpose",
  midiVelocity: "MIDI Velocity",
  stereosplitter: "Stereo Splitter",
  stereomerger: "Stereo Merger",
  fade: "Fade",
};

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Stepped params carry no labels, so name them here.
// Keyed by NodeKind, then param name.
// Unlisted ones show raw integers.
const CC_NAMES: Record<number, string> = {
  1: "Mod Wheel",
  2: "Breath",
  4: "Foot",
  7: "Volume",
  10: "Pan",
  11: "Expression",
  64: "Sustain",
  71: "Resonance",
  74: "Cutoff",
};
const STEPPED_OPTION_LABELS: Record<string, Record<string, string[]>> = {
  // MidiToControl CC 0..127, with common GM names.
  midiToControl: {
    "CC Number": Array.from({ length: 128 }, (_, i) => {
      const name = CC_NAMES[i];
      return name ? `${i} ${name}` : String(i);
    }),
  },
  // MidiOutput Channel: 0 keeps, 1..16 forces.
  midiOutput: {
    Channel: ["Off", ...Array.from({ length: 16 }, (_, i) => String(i + 1))],
  },
  // PianoInputProcessor.h Timing.
  pianoInput: { Timing: ["Direct", "Stable"] },
  // MidiSplitterProcessor.h Mode order.
  midiSplitter: { Mode: ["Key", "Velocity", "Channel", "Round Robin"] },
  // FilterProcessor.h Mode order.
  filter: {
    Mode: ["Low-pass", "High-pass", "Band-pass", "Low-shelf", "High-shelf", "Peak"],
    // FilterProcessor::Slope order.
    Slope: ["6 dB/oct", "12 dB/oct", "24 dB/oct"],
  },
  // ReverbProcessor Mode and Interval order.
  reverb: {
    Mode: ["Room", "Chamber", "Hall", "Plate", "Ambient"],
    Interval: ["+12", "+7", "+19", "-12"],
  },
  // CompressorProcessor.h DetectionMode order.
  compressor: { Detect: ["Peak", "RMS"] },
  // SaturationProcessor.h enum orders. SaturationNode.tsx reuses them.
  saturation: {
    "Mode A": [...SATURATION_MODE_LABELS],
    "Mode B": [...SATURATION_MODE_LABELS],
    "Stereo Mode": ["L/R", "M/S"],
    Oversampling: ["Off", "2x", "4x", "8x", "16x"],
    "OS Filter": ["IIR", "FIR"],
  },
  // PhaserProcessor Stages: index i is 2*(i+1).
  phaser: { Stages: ["2", "4", "6", "8", "10", "12"] },
  // LimiterProcessor Lookahead: index equals ms.
  limiter: { Lookahead: ["Off", ...Array.from({ length: 10 }, (_, i) => `${i + 1} ms`)] },
  // PitchShifterProcessor::Mode order.
  pitchShifter: { Mode: ["Live", "HQ"] },
  // GateProcessor::Mode order.
  gate: { Mode: ["Gate", "Expander"] },
  // VocoderProcessor::Carrier and bandCountOptions order.
  vocoder: { Carrier: ["External", "Saw", "Noise"], Bands: ["8", "12", "16", "20", "24", "32"] },
  // ParametricEqProcessor.h order.
  // ParametricEqNode passes short names, covering all bands.
  parametricEq: {
    Type: ["Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch"],
    Slope: ["12 dB/oct", "24 dB/oct", "48 dB/oct"],
  },
  // NoiseModulator Steps: 1 continuous, 2..24 quantize.
  noiseModulator: {
    Steps: ["Off", ...Array.from({ length: 23 }, (_, i) => String(i + 2))],
    // 1 is Off.
    Length: ["Off", ...Array.from({ length: 31 }, (_, i) => String(i + 2))],
    // NoiseModulatorProcessor::Curve and ::Retrig order.
    // "Lin" keeps the select one column.
    Curve: ["Ease", "Lin", "Exp"],
    Retrig: ["Next", "Reset", "Hold"],
  },
  lfo: {
    // LfoProcessor.h Waveform order.
    Waveform: ["Sine", "Triangle", "Square", "Saw"],
    // Synced Rate is a LengthField in LfoNode.tsx.
  },
  // MidiSwitchMode order.
  midiSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // AudioSwitchMode order.
  audioSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // Same engine as audioSwitch.
  modSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // OscillatorProcessor.h enum orders. Sub Octave 0 is -1.
  oscillator: {
    Waveform: ["Sine", "Triangle", "Square", "Saw", "Noise", "Custom"],
    "B Waveform": ["Sine", "Triangle", "Square", "Saw", "Noise", "Custom"],
    "Voice Mode": ["Poly", "Mono", "Legato"],
    "Glide Mode": ["Always", "Legato"],
    "Detune Curve": ["Linear", "Super"],
    "Sub Shape": ["Sine", "Square"],
    "Sub Octave": ["-1 oct", "-2 oct"],
  },
    // EnvelopeProcessor.cpp table order.
  // Documentation only: EnvelopeNode uses NoteLengthMenu.
  envelope: {
    "Attack Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Decay Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Release Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Attack Mod": ["Straight", "Dotted", "Triplet"],
    "Decay Mod": ["Straight", "Dotted", "Triplet"],
    "Release Mod": ["Straight", "Dotted", "Triplet"],
  },
  // CurveLfoProcessor.cpp beatsPerDivision order.
  curveLfo: {
    Rate: ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
  },
  // ScaleFitProcessor.h order. Root 0 is C.
  // Scale and Snap serve Group mirror knobs.
  scaleFit: {
    Root: ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"],
    Scale: [...SCALE_FIT_SCALE_LABELS],
    Snap: [...SCALE_FIT_SNAP_LABELS],
    Degrees: [...SCALE_FIT_DEGREE_LABELS],
  },
  // Sequencer Key/Octave render in SequencerNode.tsx.
  // DelayProcessor.cpp tables, passed through by DelayNode.tsx.
  delay: {
    "L Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "R Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "L Mod": ["Straight", "Dotted", "Triplet"],
    "R Mod": ["Straight", "Dotted", "Triplet"],
  },
  // AudioLoop LoopMode/TriggerMode order, listed for completeness.
  audioLoop: {
    "Loop Mode": ["Loop", "One-Shot"],
    "Trigger Mode": ["Global", "Trigger", "Hold"],
  },
  // Arpeggiator enums, for generic views like Group.
  // MathProcessor.h Op order.
  math: {
    Op: [...MATH_OP_LABELS],
  },
  // GranularProcessor.h enums, via granularShared.ts.
  granular: {
    Source: [...GRANULAR_SOURCE_LABELS],
    Window: [...GRANULAR_WINDOW_LABELS],
  },
  arpeggiator: {
    Mode: [...ARP_MODE_LABELS],
    Rate: [...ARP_RATE_LABELS],
    Feel: [...ARP_FEEL_LABELS],
    Octaves: [...ARP_OCTAVE_LABELS],
  },
  // From PitchTrackerProcessor::minNote up.
  pitchTracker: {
    "Range Low": [...PITCH_TRACKER_RANGE_LABELS],
    "Range High": [...PITCH_TRACKER_RANGE_LABELS],
  },
};


export function steppedOptionLabels(kind: string | undefined, name: string): readonly string[] | undefined {
  return kind ? STEPPED_OPTION_LABELS[kind]?.[name] : undefined;
}

function steppedOptions(kind: string | undefined, name: string, rangeStart: number, rangeEnd: number): SelectOption[] {
  const known = steppedOptionLabels(kind, name);
  const count = Math.round(rangeEnd - rangeStart) + 1;
  return Array.from({ length: count }, (_, i) => {
    const value = rangeStart + i;
    const label = known?.[i] ?? String(value);
    // Drop "/oct" so it fits one column.
    const short = label.endsWith(" dB/oct") ? label.slice(0, -4) : undefined;
    return { value, label, short };
  });
}

// Selects with short labels take one column.
const SHORT_LABEL_CHARS = 5;
export function selectSpan(options: readonly SelectOption[]): 1 | 2 {
  return options.every((o) => (o.short ?? o.label).length <= SHORT_LABEL_CHARS) ? 1 : 2;
}

// Node control grid: name, control, value lines.
// All controls share this anatomy, so rows align.
// Column count comes from --param-cols in nodes.css.

export type CellSpan = 1 | 2 | "full";

// Short names for cells that fit ten capitals.
// The tooltip keeps the full name.
const CELL_LABELS: Record<string, string> = {
  "Panic on Stop": "Panic",
  "Low Cut Freq": "Low Cut",
  "High Cut Freq": "High Cut",
  Modulation: "Mod",
  "Start Offset": "Offset",
  "Output Gain": "Out Gain",
  "Makeup Gain": "Makeup",
  "Unison Voices": "Voices",
  "Unison Detune": "Detune",
  "Coarse Tune": "Coarse",
  "Fine Tune": "Fine",
  "Pitch Spread": "Spread",
  "Filter Freq": "Freq",
  "Filter Width": "Width",
  "Emphasis Freq": "Emphasis",
  "Feedback Tone": "FB Tone",
  // The group title already says Bass or Duck.
  "Bass Decay": "Time",
  Duck: "Amount",
  "Duck Release": "Release",
};

export function cellLabel(name: string): string {
  return CELL_LABELS[name] ?? name;
}

function spanClass(span: CellSpan): string {
  return span === 2 ? " device-node__param--span2" : span === "full" ? " device-node__param--full" : "";
}

// Non-knob grid cell. `corner` holds the grp chip.
export function ParamCell({
  name,
  span = 1,
  value,
  valueClassName,
  className,
  corner,
  children,
  ...rest
}: {
  name: string;
  span?: CellSpan;
  value?: React.ReactNode;
  valueClassName?: string;
  className?: string;
  corner?: React.ReactNode;
  children: React.ReactNode;
  ref?: React.Ref<HTMLDivElement>;
} & Omit<React.HTMLAttributes<HTMLDivElement>, "className" | "children">) {
  return (
    <div
      {...rest}
      className={`device-node__param device-node__param--control${spanClass(span)}${className ? ` ${className}` : ""}`}
    >
      <span className="device-node__param-name" title={name}>
        {cellLabel(name)}
      </span>
      <div className="device-node__param-ctl">{children}</div>
      {value !== undefined && <span className={`device-node__param-value ${valueClassName ?? ""}`}>{value}</span>}
      {corner}
    </div>
  );
}

// Titled group; `cols` overrides the column count.
export function ParamGroup({
  title,
  extra,
  cols,
  off,
  children,
}: {
  title: string;
  extra?: React.ReactNode;
  cols?: number;
  off?: boolean;
  children?: React.ReactNode;
}) {
  return (
    <div className={`param-group${off ? " param-group--off" : ""}`}>
      <div className="param-group__header">
        <span className="param-group__title">{title}</span>
        <span className="param-group__rule" />
        {extra}
      </div>
      {children && (
        <div className="param-grid" style={cols ? ({ "--param-cols": cols } as React.CSSProperties) : undefined}>
          {children}
        </div>
      )}
    </div>
  );
}

// Half-width two-column group.
export function ParamSide({ children }: { children: React.ReactNode }) {
  return <div className="param-side">{children}</div>;
}

// Pairs groups side by side, in order.
export function pairGroups(groups: React.ReactNode[]): React.ReactNode[] {
  const out: React.ReactNode[] = [];
  for (let i = 0; i < groups.length; i += 2) {
    out.push(
      <ParamSide key={i}>
        {groups[i]}
        {groups[i + 1]}
      </ParamSide>
    );
  }
  return out;
}

// The only control a group title carries.
export function ParamGroupChip({
  on,
  label,
  title,
  disabled,
  onClick,
}: {
  on: boolean;
  label: string;
  title?: string;
  disabled?: boolean;
  onClick: () => void;
}) {
  return (
    <button
      type="button"
      aria-pressed={on}
      title={title}
      disabled={disabled}
      onClick={onClick}
      className={chipButtonClass(on ? "selected" : "neutral", "param-group__toggle")}
    >
      {label}
    </button>
  );
}

// One-step param as a group title chip.
export function ParamGroupToggle({ nodeId, param, label }: { nodeId: number; param: ParamDescriptor; label: string }) {
  const on = param.value >= 0.5;
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="param-group__toggle-wrap">
      <ParamGroupChip
        on={on}
        label={label}
        onClick={() => {
          const v = on ? 0 : 1;
          useGraphStore.getState().setParamValueLive(nodeId, param.id, v);
          void useGraphStore.getState().setParamValue(nodeId, param.id, v);
        }}
      />
    </MidiLearnMenu>
  );
}

// On-demand group behind its title chip.
// Open state is session-only, not persisted.
const openParamGroups = new Map<string, boolean>();

export function CollapsibleParamGroup({
  nodeId,
  title,
  cols,
  children,
}: {
  nodeId: number;
  title: string;
  cols?: number;
  children: React.ReactNode;
}) {
  const key = `${nodeId}:${title}`;
  const [open, setOpen] = useState(() => openParamGroups.get(key) ?? false);
  const toggle = () => {
    openParamGroups.set(key, !open);
    setOpen(!open);
  };
  return (
    <ParamGroup
      title={title}
      cols={cols}
      extra={
        <ParamGroupChip
          on={open}
          label={open ? "Hide" : "Show"}
          title={open ? `Hide ${title}` : `Show ${title}`}
          onClick={toggle}
        />
      }
    >
      {open ? children : undefined}
    </ParamGroup>
  );
}

// Two toggle params as a chip pair.
export function ParamToggleDuo({
  nodeId,
  name,
  params,
}: {
  nodeId: number;
  name: string;
  params: readonly { param: ParamDescriptor; label: string }[];
}) {
  return (
    <ParamCell name={name}>
      <span className="param-duo">
        {params.map(({ param, label }) => {
          const on = param.value >= 0.5;
          return (
            <MidiLearnMenu key={param.id} nodeId={nodeId} paramId={param.id} className="param-duo__wrap">
              <button
                type="button"
                aria-pressed={on}
                title={param.name}
                onClick={() => {
                  const v = on ? 0 : 1;
                  useGraphStore.getState().setParamValueLive(nodeId, param.id, v);
                  void useGraphStore.getState().setParamValue(nodeId, param.id, v);
                }}
                className={`nodrag param-duo__chip${on ? " param-duo__chip--on" : ""}`}
              >
                {label}
              </button>
            </MidiLearnMenu>
          );
        })}
      </span>
    </ParamCell>
  );
}

// A modulation source on a param.
// Control edge or MIDI mapping, same depth knob.
// Only the store actions differ.
interface DepthSource {
  key: string;
  amount: number;
  unipolar: boolean;
  color: string;
  onAmountChangeLive: (v: number) => void;
  onAmountCommit: (v: number) => Promise<void>;
  onUnipolarToggle: () => void;
}

// Local value while editing, else store value.
function useDepthAmount(
  amount: number,
  onAmountChangeLive: (v: number) => void,
  onAmountCommit: (v: number) => Promise<void>
) {
  const [localAmount, setLocalAmount] = useState(amount);
  const [dragging, setDragging] = useState(false);

  useEffect(() => {
    if (!dragging) setLocalAmount(amount);
  }, [amount, dragging]);

  const handleChange = (v: number) => {
    setDragging(true);
    setLocalAmount(v);
    onAmountChangeLive(v);
  };
  const handleCommit = async (v: number) => {
    setLocalAmount(v);
    await onAmountCommit(v);
    setDragging(false);
  };
  const valueEdit = useNumericValueEdit(-1, 1, handleChange, handleCommit, paramEditScale("percent"));
  return { localAmount, dragging, handleChange, handleCommit, valueEdit };
}

function depthLabel(amount: number): string {
  return formatPercent(amount, true);
}

// Bipolar swings both ways: ± or, inverted, ∓.
function depthChipLabel(amount: number, unipolar: boolean): string {
  if (unipolar) return depthLabel(amount);
  const magnitude = formatPercent(Math.abs(amount));
  return `${amount < 0 ? "∓" : "±"}${magnitude}`;
}

// Full depth row, used by popover and MidiPanel.
function ModulationAmountRow({
  amount,
  unipolar,
  color,
  onAmountChangeLive,
  onAmountCommit,
  onUnipolarToggle,
}: {
  amount: number;
  unipolar: boolean;
  color: string;
  onAmountChangeLive: (v: number) => void;
  onAmountCommit: (v: number) => Promise<void>;
  onUnipolarToggle: () => void;
}) {
  const { localAmount, handleChange, handleCommit, valueEdit } = useDepthAmount(amount, onAmountChangeLive, onAmountCommit);

  return (
    <div className="device-node__mod-row" style={{ color }}>
      <Knob
        value={localAmount}
        min={-1}
        max={1}
        size={16}
        color={color}
        defaultValue={0}
        onChange={handleChange}
        onCommit={handleCommit}
        arcOrigin={0}
        onRequestEdit={() => valueEdit.startEdit(localAmount)}
        onQuickToggle={onUnipolarToggle}
      />
      <KnobValueText edit={valueEdit} className="device-node__mod-value">
        {depthLabel(localAmount)}
      </KnobValueText>
      <button
        type="button"
        title={
          unipolar
            ? "Unipolar — only pushes the target above its base value. Click for bipolar."
            : "Bipolar — pushes the target above and below its base value. Click for unipolar."
        }
        onClick={onUnipolarToggle}
        className={chipButtonClass("active")}
      >
        {unipolar ? "uni" : "bi"}
      </button>
    </div>
  );
}

// Amber depth knob for a MIDI mapping.
// Also used by MidiPanel.tsx.
export function MidiMappingAmountRow({ mappingId, amount, unipolar }: { mappingId: number; amount: number; unipolar: boolean }) {
  const setMidiMappingAmount = useGraphStore((s) => s.setMidiMappingAmount);
  const setMidiMappingAmountLive = useGraphStore((s) => s.setMidiMappingAmountLive);
  const setMidiMappingUnipolar = useGraphStore((s) => s.setMidiMappingUnipolar);

  return (
    <ModulationAmountRow
      amount={amount}
      unipolar={unipolar}
      color={PORT_COLORS.midi}
      onAmountChangeLive={(v) => setMidiMappingAmountLive(mappingId, v)}
      onAmountCommit={(v) => setMidiMappingAmount(mappingId, v)}
      onUnipolarToggle={() => void setMidiMappingUnipolar(mappingId, !unipolar)}
    />
  );
}

const CORNER_CHIP_SIZE = 16;

// Matches Palette.tsx's LfoIcon.
function LfoGlyph({ size, x, y }: { size: number; x?: number; y?: number }) {
  return (
    <svg x={x} y={y} viewBox="0 0 16 16" width={size} height={size} aria-hidden fill="none">
      <path d="M1 8 C3 2 5 2 8 8 C11 14 13 14 15 8" stroke="currentColor" strokeWidth="2" strokeLinecap="round" />
    </svg>
  );
}

// One source: the chip is its depth knob.
// Hover or drag stretches it into a depth pill.
function DepthChip({
  source,
  disabled,
  onActiveChange,
}: {
  source: DepthSource;
  disabled?: boolean;
  onActiveChange: (active: boolean) => void;
}) {
  const { localAmount, dragging, handleChange, handleCommit, valueEdit } = useDepthAmount(
    source.amount,
    source.onAmountChangeLive,
    source.onAmountCommit
  );
  const [hovered, setHovered] = useState(false);
  const active = hovered || dragging;
  useEffect(() => {
    onActiveChange(active);
  }, [active, onActiveChange]);
  useEffect(() => () => onActiveChange(false), [onActiveChange]);
  const glyph = 9;
  const offset = (CORNER_CHIP_SIZE - glyph) / 2;
  return (
    <span
      className={`nodrag device-node__param-corner device-node__param-corner--right device-node__param-corner--on device-node__mod-chip${active ? " device-node__mod-chip--open" : ""}`}
      style={{ "--depth-color": source.color } as React.CSSProperties}
      onPointerEnter={() => setHovered(true)}
      onPointerLeave={() => setHovered(false)}
    >
      <RadixPopover.Trigger asChild>
        <span
          className="device-node__corner-chip device-node__depth-knob"
          style={{ color: source.color }}
          title="Drag for depth, click for sources"
        >
          <Knob
            value={localAmount}
            min={-1}
            max={1}
            size={CORNER_CHIP_SIZE}
            color={source.color}
            defaultValue={0}
            arcOrigin={0}
            variant="ring"
            glyph={<LfoGlyph size={glyph} x={offset} y={offset} />}
            clickable
            disabled={disabled}
            onChange={handleChange}
            onCommit={handleCommit}
            onRequestEdit={() => valueEdit.startEdit(localAmount)}
            menuItems={[{ label: source.unipolar ? "Make Bipolar" : "Make Unipolar", onSelect: source.onUnipolarToggle }]}
            onQuickToggle={source.onUnipolarToggle}
          />
        </span>
      </RadixPopover.Trigger>
      <KnobValueText edit={valueEdit} className="device-node__depth-readout">
        {depthChipLabel(localAmount, source.unipolar)}
      </KnobValueText>
    </span>
  );
}

// Top-right chip: Control In toggle, depth, source list.
// Zero sources: a plain toggle. Two or more: a count.
function ModChip({
  sources,
  modInputOn,
  canToggleInput,
  disabled,
  onToggleInput,
  onDepthActiveChange,
}: {
  sources: DepthSource[];
  modInputOn: boolean;
  canToggleInput: boolean;
  disabled?: boolean;
  onToggleInput: () => void;
  onDepthActiveChange: (active: boolean) => void;
}) {
  const [open, setOpen] = useState(false);
  const cornerClass = "device-node__param-corner device-node__param-corner--right device-node__corner-chip";
  if (sources.length === 0) {
    if (!canToggleInput) return null;
    const label = modInputOn ? "Remove modulation input" : "Add modulation input";
    return (
      <button
        type="button"
        disabled={disabled}
        title={label}
        aria-label={label}
        onClick={onToggleInput}
        className={chipButtonClass(
          modInputOn ? "active" : "neutral",
          `chip-button--icon ${cornerClass}${modInputOn ? " device-node__param-corner--on" : ""}`
        )}
      >
        <LfoGlyph size={9} />
      </button>
    );
  }
  return (
    <RadixPopover.Root open={open} onOpenChange={setOpen}>
      {sources.length === 1 ? (
        <DepthChip source={sources[0]} disabled={disabled} onActiveChange={onDepthActiveChange} />
      ) : (
        <RadixPopover.Trigger asChild>
          <button
            type="button"
            disabled={disabled}
            title={`${sources.length} modulation sources`}
            aria-label={`${sources.length} modulation sources`}
            className={chipButtonClass(
              "active",
              `chip-button--icon ${cornerClass} device-node__param-corner--on device-node__corner-chip--count`
            )}
          >
            {sources.length}
          </button>
        </RadixPopover.Trigger>
      )}
      <RadixPopover.Portal>
        <DismissiblePopoverContent
          onClose={() => setOpen(false)}
          side="bottom"
          sideOffset={6}
          className="device-node__depth-popover popup-surface"
        >
          {sources.map((s) => (
            <ModulationAmountRow
              key={s.key}
              amount={s.amount}
              unipolar={s.unipolar}
              color={s.color}
              onAmountChangeLive={s.onAmountChangeLive}
              onAmountCommit={s.onAmountCommit}
              onUnipolarToggle={s.onUnipolarToggle}
            />
          ))}
          {canToggleInput && (
            <button
              type="button"
              className={chipButtonClass("action", "device-node__depth-popover-action")}
              onClick={() => {
                setOpen(false);
                onToggleInput();
              }}
            >
              {modInputOn ? "Remove modulation input" : "Add modulation input"}
            </button>
          )}
        </DismissiblePopoverContent>
      </RadixPopover.Portal>
    </RadixPopover.Root>
  );
}

// Overview "reveal in graph" button.
// SVG, not a glyph, so icons align across fonts.
// Exported for GroupNode.tsx and MacroNode.tsx.
export function RevealButton({ nodeId }: { nodeId: number }) {
  const revealNodeInGraph = useGraphStore((s) => s.revealNodeInGraph);
  return (
    <button
      type="button"
      // Header pointerdown starts a drag, so stop it.
      onPointerDown={(e) => e.stopPropagation()}
      onClick={(e) => {
        e.stopPropagation();
        revealNodeInGraph(nodeId);
      }}
      title="Reveal in graph"
      aria-label="Reveal in graph"
      className="nodrag ghost-button device-node__reveal-button"
    >
      <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden>
        <path
          d="M3 1.5 L7 5 L3 8.5"
          fill="none"
          stroke="currentColor"
          strokeWidth="1.4"
          strokeLinecap="round"
          strokeLinejoin="round"
        />
      </svg>
    </button>
  );
}

// Shared double-click rename title, via renameNode.
// Also renders RevealButton in the Overview.
// GroupNode and MacroNode keep their own titles.

// Ctrl+R rename. Main canvas only, not the Overview.
export function useNodeRenameRequest(nodeId: number, startEditing: () => void) {
  const isOverview = useIsOverview();
  const requested = useGraphStore((s) => s.pendingRenameNodeId === nodeId);
  const consumePendingRename = useGraphStore((s) => s.consumePendingRename);
  useEffect(() => {
    if (!requested || isOverview) return;
    consumePendingRename();
    startEditing();
  }, [requested, isOverview, consumePendingRename, startEditing]);
}

export function NodeTitle({
  nodeId,
  name,
  fallback,
  className = "device-node__title",
}: {
  nodeId: number;
  name?: string;
  // Shown when name is blank.
  fallback: string;
  className?: string;
}) {
  const isOverview = useIsOverview();
  const renameNode = useGraphStore((s) => s.renameNode);
  const [isEditing, setIsEditing] = useState(false);
  const [localName, setLocalName] = useState(name?.trim() || fallback);
  const inputRef = useRef<HTMLInputElement>(null);
  useNodeRenameRequest(nodeId, useCallback(() => setIsEditing(true), []));

  useEffect(() => {
    if (!isEditing) setLocalName(name?.trim() || fallback);
  }, [name, fallback, isEditing]);

  useEffect(() => {
    if (isEditing) inputRef.current?.select();
  }, [isEditing]);

  function commitName() {
    setIsEditing(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== name) void renameNode(nodeId, trimmed);
    else setLocalName(name?.trim() || fallback);
  }

  if (isEditing) {
    return (
      <>
        <input
          ref={inputRef}
          type="text"
          className={`nodrag device-node__title-input truncate-fill ${className}`}
          value={localName}
          onChange={(e) => setLocalName(e.target.value)}
          onBlur={commitName}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") {
              setLocalName(name?.trim() || fallback);
              setIsEditing(false);
            }
          }}
          onPointerDown={(e) => e.stopPropagation()}
        />
        {isOverview && <RevealButton nodeId={nodeId} />}
      </>
    );
  }

  return (
    <>
      <span
        className={`truncate-fill ${className}`}
        onDoubleClick={(e) => {
          e.stopPropagation();
          setIsEditing(true);
        }}
        title="Double-click to rename"
      >
        {localName}
      </span>
      {isOverview && <RevealButton nodeId={nodeId} />}
    </>
  );
}

// Shared knob wrapper binding Knob to store params.
// A stepped param with one step is a switch.
// More steps render a select; `kind` supplies labels.
export function GroupExposeButton({
  nodeId,
  paramId,
  exposedToGroup,
  className,
}: {
  nodeId: number;
  paramId: number;
  exposedToGroup: boolean;
  // E.g. ParamKnob's corner slot.
  className?: string;
}) {
  const isOverview = useIsOverview();
  // Structural change, so hidden in the Overview.
  if (isOverview) return null;
  return (
    <button
      type="button"
      title={exposedToGroup ? "Remove from parent Group's box" : "Expose on parent Group's box"}
      aria-label={exposedToGroup ? "Remove from parent Group's box" : "Expose on parent Group's box"}
      onClick={() => void useGraphStore.getState().exposeGroupParam(nodeId, paramId, !exposedToGroup)}
      className={chipButtonClass(exposedToGroup ? "warn" : "neutral", `chip-button--icon device-node__corner-chip ${className ?? ""}`)}
    >
      {/* Matches Palette.tsx's GroupIcon. */}
      <svg viewBox="0 0 16 16" width="9" height="9" aria-hidden fill="none">
        <rect x="1.5" y="1.5" width="13" height="13" rx="1.5" stroke="currentColor" strokeWidth="1.8" strokeDasharray="3 2.2" />
        <circle cx="8" cy="8" r="2" fill="currentColor" />
      </svg>
    </button>
  );
}

// Live modulated value pill, mounted only while needed.
// Painted or written directly, never re-rendering per tick.
function ModulatedValueText({
  modulatedKey,
  format,
  rangeStart,
  className = "device-node__param-live-pill",
}: {
  modulatedKey: string;
  format: ParamFormat;
  rangeStart: number;
  className?: string;
}) {
  const ref = useRef<HTMLSpanElement>(null);
  const textOf = (v: number | undefined) => (v === undefined ? "" : formatParamValue(format, v, rangeStart));
  const slot = useLiveSlot({
    kind: "knob.modValue",
    sources: [{ channel: "modulatedValues", key: modulatedKey }],
    parts: () => [ref.current],
    draw(ctx, [part]) {
      drawTextIn(ctx, part, textOf(liveStore.get("modulatedValues", modulatedKey)));
    },
    debug: () => liveStore.get("modulatedValues", modulatedKey),
  });
  useLiveEffect("modulatedValues", slot.active ? undefined : modulatedKey, (v) => {
    if (ref.current) ref.current.textContent = textOf(v);
  });
  return <span ref={ref} className={className} />;
}

export function ParamKnob({
  nodeId,
  paramId,
  name,
  value,
  rangeStart,
  rangeEnd,
  resetValue,
  stepped,
  logarithmic,
  mappedControlPort,
  kind,
  exposedToGroup,
  canExposeToGroup,
  format,
  disabled,
  fixedModInput,
  layout = "cell",
  trail,
  span,
}: {
  nodeId: number;
  paramId: number;
  name: string;
  value: number;
  rangeStart: number;
  rangeEnd: number;
  // Double-click reset target, ParamDescriptor::resetValue.
  resetValue?: number;
  stepped?: boolean;
  // Required, from ParamDescriptor::logarithmic.
  logarithmic: boolean;
  mappedControlPort?: number;
  kind?: string;
  // canExposeToGroup: the node itself is inside a group.
  exposedToGroup?: boolean;
  canExposeToGroup?: boolean;
  // Pass when renaming a param, or lookup misses.
  format?: ParamFormat;
  // Disables knob and "mod" toggle. Value is kept.
  disabled?: boolean;
  // Control In is built in, so hide "mod".
  fixedModInput?: boolean;
  // "row": dial left, text right, then `trail`.
  // Continuous params only.
  layout?: "cell" | "row";
  trail?: React.ReactNode;
  // Overrides a stepped select's column span.
  span?: CellSpan;
}) {
  // Hides "mod" in the Overview: structural.
  const isOverview = useIsOverview();
  const valueFormat = format ?? paramFormatFor(kind, name);

  // Live changes call setParamValueLive, without refetch.
  // onCommit does the single undoable commit.
  const [localValue, setLocalValue] = useState(value);
  const [dragging, setDragging] = useState(false);
  const [hovered, setHovered] = useState(false);
  // Mod chip hovered or dragged: live value replaces the set value.
  const [depthActive, setDepthActive] = useState(false);
  // Not subscribed: ~470 knobs made selectors run thousands.
  const graph = useGraphStore.getState;
  const setParamValue = (n: number, p: number, v: number) => graph().setParamValue(n, p, v);
  const setParamValueLive = (n: number, p: number, v: number) => graph().setParamValueLive(n, p, v);

  // Boolean selector, so learn re-renders one knob.
  const isMidiLearningThis = useGraphStore(
    (s) =>
      s.midiLearnState.active && s.midiLearnState.targetNodeId === nodeId && s.midiLearnState.targetParamId === paramId
  );
  const toggleMidiLearn = () => {
    if (isMidiLearningThis) void graph().cancelMidiLearn();
    else void graph().startMidiLearn(nodeId, paramId);
  };

  // Indexed lookup with a stable reference for zustand.
  const modulationEdges = useGraphStore((s) => edgesTargeting(s, nodeId, mappedControlPort));

  // MIDI mappings need no Control port.
  // Needed before the modulation dot below.
  const midiMappingsForThisParam = useGraphStore((s) => midiMappingsForParam(s, nodeId, paramId));

  // Key into modulatedValues, undefined when not driven.
  // MIDI mappings and automation drive it without ports.
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, paramId, kind === "group"));
  const toggleArrangement = () => void graph().setParamInArrangement(nodeId, paramId, !isAutomated);

  const modulatedKey =
    mappedControlPort === undefined && midiMappingsForThisParam.length === 0 && !isAutomated ? undefined : `${nodeId}:${paramId}`;
  // An empty Control In has nothing to report.
  const showModulatedValue =
    modulatedKey !== undefined && (modulationEdges.length > 0 || midiMappingsForThisParam.length > 0 || isAutomated);
  // Follows amount drags live.
  const modSpan = useGraphStore(useShallow((s) => modulationSpan(s, modulationEdges, midiMappingsForThisParam)));

  // Adopt external changes unless mid-interaction.
  useEffect(() => {
    if (!dragging) setLocalValue(value);
  }, [value, dragging]);

  // Continuous server-side, but whole-number only here.
  // Typed entry must round the same way.
  const isIntegerKnob =
    (name === "Semitones" && kind === "midiTranspose") ||
    (kind === "sequencer" && (name === "Pitch Mod" || name === "Seed")) ||
    (kind === "midiVelocity" && name !== "Scale") ||
    kind === "midiSplitter" ||
    (kind === "midiClock" && (name === "Pitch" || name === "Velocity")) ||
    (kind === "noiseModulator" && (name === "Seed" || name === "Root" || name === "Range")) ||
    (kind === "sampler" && (name === "Root" || name === "Bend Range"));

  const handleChange = (v: number) => {
    const next = isIntegerKnob ? Math.round(v) : v;
    setDragging(true);
    setLocalValue(next);
    setParamValueLive(nodeId, paramId, next);
  };
  const handleCommit = async (v: number) => {
    const next = isIntegerKnob ? Math.round(v) : v;
    setLocalValue(next);
    // Commit before clearing `dragging`, or value flickers back.
    await setParamValue(nodeId, paramId, next);
    setDragging(false);
  };
  // Every hook stays above the stepped early returns.
  const valueEdit = useNumericValueEdit(rangeStart, rangeEnd, handleChange, handleCommit, paramEditScale(valueFormat));

  // Stepped params are never modulation targets.
  const groupCorner = canExposeToGroup ? (
    <GroupExposeButton
      nodeId={nodeId}
      paramId={paramId}
      exposedToGroup={!!exposedToGroup}
      className={`device-node__param-corner device-node__param-corner--left${exposedToGroup ? " device-node__param-corner--on" : ""}`}
    />
  ) : undefined;
  const commitStep = async (v: number) => {
    setLocalValue(v);
    setParamValueLive(nodeId, paramId, v);
    await setParamValue(nodeId, paramId, v);
  };
  const liveStep = useLiveValue("modulatedValues", stepped && isAutomated ? `${nodeId}:${paramId}` : undefined);
  const shownStep = liveStep ?? localValue;
  const arrangementItem = (
    <RadixContextMenu.Item onSelect={toggleArrangement} className="device-node__context-menu-item popup-surface__item">
      {isAutomated ? "Remove from Arrangement" : "Add to Arrangement"}
    </RadixContextMenu.Item>
  );

  // One named step reads as a select.
  const knownLabels = kind ? STEPPED_OPTION_LABELS[kind]?.[name] : undefined;
  if (stepped && rangeEnd - rangeStart === 1 && !knownLabels) {
    const on = shownStep >= 0.5;
    return (
      <RadixContextMenu.Root>
        <RadixContextMenu.Trigger asChild>
          <div
            className={`device-node__param device-node__param--control device-node__param--switch${on ? " device-node__param--on" : ""}`}
          >
            <span className="device-node__param-name" title={name}>
              {cellLabel(name)}
            </span>
            <div className="device-node__param-ctl">
              <Switch checked={on} disabled={disabled} title={name} onChange={(checked) => void commitStep(checked ? 1 : 0)} />
              {isMidiLearningThis && <span className="midi-learn-dot" title="Listening for MIDI…" />}
            </div>
            <span className="device-node__param-value">{on ? "On" : "Off"}</span>
            {groupCorner}
          </div>
        </RadixContextMenu.Trigger>
        <RadixContextMenu.Portal>
          <RadixContextMenu.Content className="device-node__context-menu popup-surface popup-menu">
            <RadixContextMenu.Item
              onSelect={toggleMidiLearn}
              className="device-node__context-menu-item popup-surface__item"
            >
              {isMidiLearningThis ? "Cancel MIDI Learn" : "MIDI Learn"}
            </RadixContextMenu.Item>
            {arrangementItem}
          </RadixContextMenu.Content>
        </RadixContextMenu.Portal>
      </RadixContextMenu.Root>
    );
  }

  if (stepped) {
    const options = steppedOptions(kind, name, rangeStart, rangeEnd);
    return (
      <RadixContextMenu.Root>
        <RadixContextMenu.Trigger asChild>
          <ParamCell name={name} span={span ?? selectSpan(options)} corner={groupCorner}>
            <Select options={options} value={Math.round(shownStep)} onChange={commitStep} disabled={disabled} />
          </ParamCell>
        </RadixContextMenu.Trigger>
        <RadixContextMenu.Portal>
          <RadixContextMenu.Content className="device-node__context-menu popup-surface popup-menu">
            {arrangementItem}
          </RadixContextMenu.Content>
        </RadixContextMenu.Portal>
      </RadixContextMenu.Root>
    );
  }

  // Control edges first, then MIDI mappings.
  const depthSources: DepthSource[] = [
    ...(mappedControlPort === undefined ? [] : modulationEdges).map(
      (e): DepthSource => ({
        key: `edge-${e.id}`,
        amount: e.data?.amount ?? 0,
        unipolar: e.data?.unipolar ?? false,
        color: PORT_COLORS.control,
        onAmountChangeLive: (v) => graph().setEdgeAmountLive(Number(e.id), v),
        onAmountCommit: (v) => graph().setEdgeAmount(Number(e.id), v),
        onUnipolarToggle: () => void graph().setEdgeUnipolar(Number(e.id), !(e.data?.unipolar ?? false)),
      })
    ),
    ...midiMappingsForThisParam.map(
      (m): DepthSource => ({
        key: `midi-${m.id}`,
        amount: m.amount,
        unipolar: m.unipolar,
        color: PORT_COLORS.midi,
        onAmountChangeLive: (v) => graph().setMidiMappingAmountLive(m.id, v),
        onAmountCommit: (v) => graph().setMidiMappingAmount(m.id, v),
        onUnipolarToggle: () => void graph().setMidiMappingUnipolar(m.id, !m.unipolar),
      })
    ),
  ];
  const modInputOn = mappedControlPort !== undefined;

  const isRow = layout === "row";
  const nameEl = (
    <span className="device-node__param-name" title={name}>
      {cellLabel(name)}
    </span>
  );
  const showLiveInPlace = showModulatedValue && modulatedKey !== undefined && depthActive && !valueEdit.editing;
  const valueEl = showLiveInPlace ? (
    <ModulatedValueText
      modulatedKey={modulatedKey}
      format={valueFormat}
      rangeStart={rangeStart}
      className="device-node__param-value device-node__param-value--live"
    />
  ) : (
    <KnobValueText edit={valueEdit} className="device-node__param-value">
      {formatParamValue(valueFormat, localValue, rangeStart, rangeEnd)}
    </KnobValueText>
  );

  // Vertical cell, or row with dial first.
  // Hover is tracked only where a pill shows.
  return (
    <div
      className={`device-node__param${isRow ? " device-node__param--row" : ""}`}
      onPointerEnter={showModulatedValue ? () => setHovered(true) : undefined}
      onPointerLeave={hovered ? () => setHovered(false) : undefined}
    >
      {showModulatedValue && modulatedKey !== undefined && (hovered || dragging) && !showLiveInPlace && (
        <ModulatedValueText modulatedKey={modulatedKey} format={valueFormat} rangeStart={rangeStart} />
      )}
      {!isRow && nameEl}
      <div className="device-node__param-dial">
        <Knob
          value={localValue}
          min={rangeStart}
          max={rangeEnd}
          size={isRow ? 22 : 28}
          logarithmic={logarithmic}
          defaultValue={resetValue}
          modulatedKey={modulatedKey}
          modulationSpan={modSpan}
          step={isIntegerKnob ? 1 : undefined}
          onChange={handleChange}
          onCommit={handleCommit}
          onRequestEdit={() => valueEdit.startEdit(localValue)}
          onRequestMidiLearn={toggleMidiLearn}
          learning={isMidiLearningThis}
          onToggleArrangement={toggleArrangement}
          inArrangement={isAutomated}
          disabled={disabled}
        />
      </div>
      {isRow ? (
        <span className="device-node__param-text">
          {nameEl}
          {valueEl}
        </span>
      ) : (
        valueEl
      )}
      {isRow && trail !== undefined && <div className="device-node__param-trail">{trail}</div>}
      {/* Adding or removing Control In is structural: not in the Overview. */}
      <ModChip
        sources={depthSources}
        modInputOn={modInputOn}
        canToggleInput={!isOverview && !fixedModInput}
        disabled={disabled}
        onToggleInput={() => void graph().setControlTarget(nodeId, paramId, !modInputOn)}
        onDepthActiveChange={setDepthActive}
      />
      {groupCorner}
    </div>
  );
}

// Synced Rate max: 16/1, same as backend.
const SYNC_LENGTH_MAX_BEATS = 64;

// Synced Rate length field, replacing the Hz knob.
export function SyncLengthRow({
  nodeId,
  param,
  canExposeToGroup,
  min = SIXTEENTH_BEATS,
}: {
  nodeId: number;
  param: ParamDescriptor;
  canExposeToGroup: boolean;
  // Delay/Rise reach 0, a Rate never does.
  min?: number;
}) {
  return (
    <ParamCell
      name={param.name}
      span={2}
      corner={
        canExposeToGroup ? (
          <GroupExposeButton
            nodeId={nodeId}
            paramId={param.id}
            exposedToGroup={!!param.exposedToGroup}
            className={`device-node__param-corner device-node__param-corner--left${param.exposedToGroup ? " device-node__param-corner--on" : ""}`}
          />
        ) : undefined
      }
    >
      <LengthField
        beats={param.value}
        onChange={(beats) => useGraphStore.getState().setParamValueLive(nodeId, param.id, beats)}
        onCommit={(beats) => void useGraphStore.getState().setParamValue(nodeId, param.id, beats)}
        min={min}
        max={SYNC_LENGTH_MAX_BEATS}
      />
    </ParamCell>
  );
}

export function PortRow({ port, id }: { port: PortDescriptor; id: string }) {
  const isInput = port.direction === "in";
  const color = PORT_COLORS[port.kind];
  const nodeId = useNodeId();
  const [isHovering, setIsHovering] = useState(false);
  // Overview has no wires, so no port row.
  // useIsOverview must run before the early return.
  const isOverview = useIsOverview();

  // Shift+hover previews deletion of the input's wire.
  // Key listeners catch Shift while the pointer is still.
  useEffect(() => {
    if (!isInput || !isHovering) return;
    const setPendingDeleteEdge = useGraphStore.getState().setPendingDeleteEdge;
    function onKeyChange(e: KeyboardEvent) {
      if (e.key !== "Shift") return;
      if (e.type !== "keydown") {
        setPendingDeleteEdge(null);
        return;
      }
      const edge = useGraphStore.getState().edges.find((ed) => ed.target === nodeId && ed.targetHandle === id);
      setPendingDeleteEdge(edge ? Number(edge.id) : null);
    }
    window.addEventListener("keydown", onKeyChange);
    window.addEventListener("keyup", onKeyChange);
    return () => {
      window.removeEventListener("keydown", onKeyChange);
      window.removeEventListener("keyup", onKeyChange);
    };
  }, [isInput, isHovering, id, nodeId]);

  function onPointerEnter(e: React.PointerEvent) {
    const setPendingDeleteEdge = useGraphStore.getState().setPendingDeleteEdge;
    setIsHovering(true);
    if (!isInput || !e.shiftKey || nodeId == null) return;
    const edge = useGraphStore.getState().edges.find((ed) => ed.target === nodeId && ed.targetHandle === id);
    if (edge) setPendingDeleteEdge(Number(edge.id));
  }
  function onPointerLeave() {
    setIsHovering(false);
    if (!isInput) return;
    useGraphStore.getState().setPendingDeleteEdge(null);
  }

  if (isOverview) return null;

  return (
    <div
      className="device-node__port-row"
      onPointerEnter={isInput ? onPointerEnter : undefined}
      onPointerLeave={isInput ? onPointerLeave : undefined}
    >
      <Handle
        id={id}
        type={isInput ? "target" : "source"}
        position={isInput ? Position.Left : Position.Right}
        // Debug/styling hook; isValidConnection reads store data.
        data-port-kind={port.kind}
        className="device-node__handle port-handle"
        style={{ "--port-color": color } as React.CSSProperties}
      />
      <span className={isInput ? "" : "device-node__port-name--out"} title={port.name}>
        {port.name}
      </span>
    </div>
  );
}

function DeviceNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const nodeId = Number(id);

  return (
    <div className={`device-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="device-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={KIND_LABELS[data.kind] ?? data.kind} />
      </div>

      <div className="device-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      {data.params.filter((p) => p.exposed).length > 0 && (
        <div className="device-node__params node-box__params">
          {data.params
            .filter((p) => p.exposed)
            .map((p) => (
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
                kind={data.kind}
                exposedToGroup={p.exposedToGroup}
                canExposeToGroup={data.parentGroupId !== 0}
              />
            ))}
        </div>
      )}
    </div>
  );
}

export const DeviceNode = memo(DeviceNodeImpl);
