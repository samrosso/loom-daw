/**
 * The generic node "device" — §6.2. One component renders every plain
 * ports+params NodeKind (Gain/Pan, the M11 effect nodes); what varies
 * is entirely data-driven from the NodeDescriptor (port list, param list),
 * not the component tree. Registered under every one of those kind names in
 * Canvas.tsx's nodeTypes map, so React Flow still treats them as distinct
 * types (per-kind styling hooks, selection, etc.) even though one function
 * renders all of them.
 *
 * A plugin's device node (M5) will look different enough — real GUI, format
 * badge, Edit button — to justify its own component; this one is for native
 * nodes only. Mixer (M10 polish: a per-input dB meter + Mute button next to
 * each Level knob) is native too but bespoke for the same reason — see
 * MixerNode.tsx — as are Lfo/Sampler/PianoRoll/Meter/Output/Group/
 * GroupInput/GroupOutput. ParamKnob and PortRow below are still shared by
 * all of those bespoke components, though — only the outer layout forked,
 * not the actual controls.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { Handle, Position, useNodeId, type NodeProps } from "@xyflow/react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import * as RadixPopover from "@radix-ui/react-popover";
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
import { useLiveEffect } from "@/live/useLive";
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
  // "mixer", "output", "filter", and (sidechain/GR-meter/Detect pass)
  // "compressor" are deliberately absent — Mixer renders via bespoke
  // MixerNode.tsx, Output via bespoke OutputNode.tsx, Filter via bespoke
  // FilterNode.tsx, and Compressor via bespoke CompressorNode.tsx, not this
  // generic component (see store.ts's FLOW_TYPE), so these labels would
  // never actually be read.
  pitchShifter: "Pitch Shifter",
  reverb: "Reverb",
  stereoutility: "Stereo Utility",
  // "oscillator" is deliberately absent too — bespoke OscillatorNode.tsx
  // (params grouped by usage instead of this file's flat one-per-row list)
  // renders it instead, so this label would never actually be read.
  // "lfo", "midiSwitch", "audioSwitch", and "scaleFit" are deliberately
  // absent from the generic path too — all four render via their own
  // bespoke components (LfoNode.tsx, MidiSwitchNode.tsx, AudioSwitchNode.tsx,
  // ScaleFitNode.tsx). "noiseModulator" (bespoke NoiseNode.tsx), "scaleFit",
  // "midiTranspose" and "midiVelocity" (MidiTransposeNode.tsx,
  // MidiVelocityNode.tsx) keep an entry only because they borrow the shared
  // ParamKnob; each passes its own NodeTitle fallback, so the label string
  // itself is never read.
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

// ParamDescriptor::stepped (Source/Graph/GraphTypes.h) says a param is a
// discrete choice but carries no label per step, so a stepped param whose
// range spans more than one step (see ParamKnob below for the exact
// "boolean vs. choice" split) needs its option labels named here, keyed by
// NodeKind then param name. Anything not listed (an arbitrary plugin's
// stepped param, most commonly) falls back to its raw integer value as the
// label rather than going unlabeled.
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
  // Source/Nodes/MidiToControlProcessor.h's CC Number, 0..127, with the
  // General MIDI name of the controllers people actually reach for.
  midiToControl: {
    "CC Number": Array.from({ length: 128 }, (_, i) => {
      const name = CC_NAMES[i];
      return name ? `${i} ${name}` : String(i);
    }),
  },
  // Source/Nodes/MidiOutputProcessor.h's Channel: 0 keeps each message's
  // own channel, 1..16 forces one.
  midiOutput: {
    Channel: ["Off", ...Array.from({ length: 16 }, (_, i) => String(i + 1))],
  },
  // Source/Nodes/PianoInputProcessor.h's Timing: 0 Direct, 1 Stable.
  pianoInput: { Timing: ["Direct", "Stable"] },
  // Source/Nodes/MidiSplitterProcessor.h's Mode enum. MidiSplitterNode.tsx.
  midiSplitter: { Mode: ["Key", "Velocity", "Channel", "Round Robin"] },
  // Source/Nodes/FilterProcessor.h's Mode enum, in declaration order —
  // rendered via FilterNode.tsx (bespoke, not this file's own generic path)
  // passing kind="filter" through to the shared ParamKnob below, same as
  // every other stepped param in the app.
  filter: {
    Mode: ["Low-pass", "High-pass", "Band-pass", "Low-shelf", "High-shelf", "Peak"],
    // FilterProcessor::Slope's declaration order — only meaningful for
    // Low/High/Band-pass, see FilterNode.tsx's own conditional rendering.
    Slope: ["6 dB/oct", "12 dB/oct", "24 dB/oct"],
  },
  // ReverbProcessor's Mode (FdnReverb::Mode) and Interval choices, in
  // order. ReverbNode.tsx draws Mode as chips; Interval is a select.
  reverb: {
    Mode: ["Room", "Chamber", "Hall", "Plate", "Ambient"],
    Interval: ["+12", "+7", "+19", "-12"],
  },
  // Source/Nodes/CompressorProcessor.h's DetectionMode enum, in declaration
  // order. Rendered via CompressorNode.tsx (bespoke, not this file's own
  // generic path) passing kind="compressor" through to the shared
  // ParamKnob below, same as every other stepped param in the app.
  compressor: { Detect: ["Peak", "RMS"] },
  // Source/Nodes/SaturationProcessor.h's Mode, StereoMode and OsFilter
  // enums and its Oversampling index, in declaration order.
  // SaturationNode.tsx draws its own selects from these same lists.
  saturation: {
    "Mode A": [...SATURATION_MODE_LABELS],
    "Mode B": [...SATURATION_MODE_LABELS],
    "Stereo Mode": ["L/R", "M/S"],
    Oversampling: ["Off", "2x", "4x", "8x", "16x"],
    "OS Filter": ["IIR", "FIR"],
  },
  // PhaserProcessor's Stages index: i runs 2 * (i + 1) stages. ModFxNode.tsx.
  phaser: { Stages: ["2", "4", "6", "8", "10", "12"] },
  // LimiterProcessor's Lookahead: whole ms, index == ms. LimiterNode.tsx.
  limiter: { Lookahead: ["Off", ...Array.from({ length: 10 }, (_, i) => `${i + 1} ms`)] },
  // PitchShifterProcessor::Mode's declaration order.
  pitchShifter: { Mode: ["Live", "HQ"] },
  // GateProcessor::Mode's declaration order. GateNode.tsx.
  gate: { Mode: ["Gate", "Expander"] },
  // VocoderProcessor::Carrier and bandCountOptions, in order. VocoderNode.tsx.
  vocoder: { Carrier: ["External", "Saw", "Noise"], Bands: ["8", "12", "16", "20", "24", "32"] },
  // Source/Nodes/ParametricEqProcessor.h's BandType and Slope enums, in
  // declaration order. ParametricEqNode.tsx passes each band's param
  // through ParamKnob under these short names ("Type", "Slope") rather
  // than the backend's "Band N Type", so one entry covers all 8 bands.
  parametricEq: {
    Type: ["Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch"],
    Slope: ["12 dB/oct", "24 dB/oct", "48 dB/oct"],
  },
  // Source/Nodes/NoiseModulatorProcessor.h's Steps: 1 is continuous, 2..24
  // quantize to that many levels.
  noiseModulator: {
    Steps: ["Off", ...Array.from({ length: 23 }, (_, i) => String(i + 2))],
    // Length 1 is Off, 2..32 loop that many cycles.
    Length: ["Off", ...Array.from({ length: 31 }, (_, i) => String(i + 2))],
    // NoiseModulatorProcessor::Curve and ::Retrig, in declaration order.
    // "Lin" keeps the select one column wide (SHORT_LABEL_CHARS).
    Curve: ["Ease", "Lin", "Exp"],
    Retrig: ["Next", "Reset", "Hold"],
  },
  lfo: {
    // Source/Nodes/LfoProcessor.h's Waveform enum, in declaration order.
    Waveform: ["Sine", "Triangle", "Square", "Saw"],
    // Rate (synced) is no longer a stepped division index — it's a
    // continuous beat length now, rendered via a LengthField directly in
    // LfoNode.tsx (bespoke, not this generic stepped-knob path), same
    // "continuous Bars.Beat.16th picker" migration midiSwitch/audioSwitch's
    // own Grid already went through — see ProjectController::
    // buildDescriptor's NodeKind::Lfo case. No label list needed for it
    // here.
  },
  // Source/Nodes/MidiSwitchProcessor.h's MidiSwitchMode enum, in
  // declaration order. Grid is a continuous beat length now, rendered via
  // a LengthField in MidiSwitchNode.tsx (bespoke, not this generic
  // stepped-knob path) — no label list needed for it here.
  midiSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // Source/Nodes/AudioSwitchProcessor.h's AudioSwitchMode enum — identical
  // labels to midiSwitch's own above (same enum values), kept as a
  // separate entry per this file's own per-kind convention rather than
  // sharing the "midiSwitch" key. Grid: see midiSwitch's own comment above.
  audioSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // Same engine as audioSwitch (GraphTypes.h's NodeKind::ModSwitch).
  modSwitch: {
    Mode: ["Manual", "Sequence", "Random", "Trigger"],
  },
  // Source/Nodes/OscillatorProcessor.h's Waveform enum, in declaration
  // order. "Unison Voices" is a plain 1..7 voice count, not a named enum —
  // no entry needed here, it falls back to its raw integer value as the
  // label like any other unlisted stepped param. Rendered via
  // OscillatorNode.tsx (bespoke, not this file's own generic path) passing
  // kind="oscillator" through to the shared ParamKnob below, same as every
  // other stepped param in this table.
  // The overhaul's selects follow the processor's VoiceMode, GlideMode,
  // DetuneCurve and SubShape enums; Sub Octave 0 is one octave down.
  oscillator: {
    Waveform: ["Sine", "Triangle", "Square", "Saw", "Noise", "Custom"],
    "B Waveform": ["Sine", "Triangle", "Square", "Saw", "Noise", "Custom"],
    "Voice Mode": ["Poly", "Mono", "Legato"],
    "Glide Mode": ["Always", "Legato"],
    "Detune Curve": ["Linear", "Super"],
    "Sub Shape": ["Sine", "Square"],
    "Sub Octave": ["-1 oct", "-2 oct"],
  },
    // Source/Nodes/EnvelopeProcessor.cpp's beatsPerDivision table and
  // NoteMod enum, both in declaration order — one independent Division+Mod
  // pair per stage (Attack/Decay/Release), same shape as delay's own L/R
  // pair just below. Rendered via EnvelopeNode.tsx's own NoteLengthMenu
  // directly (a two-param picker ParamKnob cannot express), kept here
  // anyway for documentation completeness only.
  envelope: {
    "Attack Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Decay Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Release Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "Attack Mod": ["Straight", "Dotted", "Triplet"],
    "Decay Mod": ["Straight", "Dotted", "Triplet"],
    "Release Mod": ["Straight", "Dotted", "Triplet"],
  },
  // Source/Nodes/CurveLfoProcessor.cpp's beatsPerDivision table, in order —
  // identical list to lfo/envelope/noiseModulator's own Rate above (same
  // table, same meaning). Rendered via CurveLfoNode.tsx (bespoke, not this
  // file's own generic path) passing kind="curveLfo" through to the shared
  // ParamKnob below.
  curveLfo: {
    Rate: ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
  },
  // Source/Nodes/ScaleFitProcessor.h's Root numbering (0 = C .. 11 = B),
  // Scale and SnapMode enums. ScaleFit renders bespoke (ScaleFitNode.tsx):
  // Root and Degrees go through the shared ParamKnob, so those lists are
  // live; Scale and Snap use ScaleFitNode's own Selects and are listed here
  // for a Group knob mirroring them.
  scaleFit: {
    Root: ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"],
    Scale: [...SCALE_FIT_SCALE_LABELS],
    Snap: [...SCALE_FIT_SNAP_LABELS],
    Degrees: [...SCALE_FIT_DEGREE_LABELS],
  },
  // Source/Nodes/SequencerProcessor.h's Key/Octave are deliberately absent
  // here — unlike every other stepped param in this table, both render
  // through a bespoke label+select field in SequencerNode.tsx itself (see
  // that file's own KEY_NAMES in ui/src/nodes/sequencerShared.ts), not this
  // file's shared ParamKnob path, so an entry here would never be read.
  // Source/Nodes/DelayProcessor.cpp's beatsPerDivision table (identical
  // list to lfo/noiseModulator's own Rate above) and NoteMod enum, both in
  // declaration order. Rendered via DelayNode.tsx (bespoke, not this file's
  // own generic path) passing kind="delay" through to the shared ParamKnob
  // below — Sync/Link/Ping Pong/Filter/Freeze need no entry here, they're
  // single-step-span booleans that auto-render as checkboxes.
  delay: {
    "L Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "R Division": ["1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1"],
    "L Mod": ["Straight", "Dotted", "Triplet"],
    "R Mod": ["Straight", "Dotted", "Triplet"],
  },
  // Source/Nodes/AudioLoopProcessor.h's LoopMode/TriggerMode enums, in
  // declaration order. Both actually render through AudioLoopNode.tsx's own
  // bespoke <select>s (a compact node header has no room for two knobs), not
  // this file's shared ParamKnob path — kept here anyway for the same
  // "every stepped param has an entry" completeness the Sequencer Key/
  // Octave comment just above explains isn't universal, only for kinds that
  // actually read this table.
  audioLoop: {
    "Loop Mode": ["Loop", "One-Shot"],
    "Trigger Mode": ["Global", "Trigger", "Hold"],
  },
  // Source/Nodes/ArpeggiatorProcessor.h's Mode enum, Rate table and Feel
  // enum, via arpeggiatorShared.ts. ArpeggiatorNode.tsx draws its own chips;
  // these are read where a param is shown generically (Overview, Group).
  // Source/Nodes/MathProcessor.h's Op enum, in declaration order.
  math: {
    Op: [...MATH_OP_LABELS],
  },
  // Source/Nodes/GranularProcessor.h's Source and Window enums, via
  // granularShared.ts. GranularNode.tsx draws its own chips.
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
  // Note names from PitchTrackerProcessor::minNote up.
  pitchTracker: {
    "Range Low": [...PITCH_TRACKER_RANGE_LABELS],
    "Range High": [...PITCH_TRACKER_RANGE_LABELS],
  },
};


function steppedOptions(kind: string | undefined, name: string, rangeStart: number, rangeEnd: number): SelectOption[] {
  const known = kind ? STEPPED_OPTION_LABELS[kind]?.[name] : undefined;
  const count = Math.round(rangeEnd - rangeStart) + 1;
  return Array.from({ length: count }, (_, i) => {
    const value = rangeStart + i;
    const label = known?.[i] ?? String(value);
    // "12 dB/oct" reads as "12 dB" in a one-column cell; the list keeps the unit.
    const short = label.endsWith(" dB/oct") ? label.slice(0, -4) : undefined;
    return { value, label, short };
  });
}

// Grid rule: a select whose every closed label is short (1/4, 4, Off, 12 dB)
// takes one column, anything longer takes two.
const SHORT_LABEL_CHARS = 5;
export function selectSpan(options: readonly SelectOption[]): 1 | 2 {
  return options.every((o) => (o.short ?? o.label).length <= SHORT_LABEL_CHARS) ? 1 : 2;
}

// ---------------------------------------------------------------------------
// The node control grid. Every control has the same anatomy: a name line in
// small capitals, a control line at the height of a knob's dial, then an
// optional value line. Knobs (ParamKnob), selects, switches and length
// fields therefore line up on the same rows of .node-box__params /
// .param-grid, whose column count comes from --param-cols (nodes.css).
// ---------------------------------------------------------------------------

export type CellSpan = 1 | 2 | "full";

// A cell's name line holds about ten capitals. Longer param names get a
// shorter label there, usually because their group title already says the
// rest (Oscillator's Unison, Delay's Filter). The tooltip keeps the full name.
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
  // Reverb's Bass and Duck groups already name the band and the effect.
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

// A non-knob control in a grid cell: a select, a switch, a length field,
// a chip pair. `corner` takes the grp chip, same slot as on a knob.
export function ParamCell({
  name,
  span = 1,
  value,
  valueClassName,
  className,
  corner,
  children,
}: {
  name: string;
  span?: CellSpan;
  value?: React.ReactNode;
  valueClassName?: string;
  className?: string;
  corner?: React.ReactNode;
  children: React.ReactNode;
}) {
  return (
    <div className={`device-node__param device-node__param--control${spanClass(span)}${className ? ` ${className}` : ""}`}>
      <span className="device-node__param-name" title={name}>
        {cellLabel(name)}
      </span>
      <div className="device-node__param-ctl">{children}</div>
      {value !== undefined && <span className={`device-node__param-value ${valueClassName ?? ""}`}>{value}</span>}
      {corner}
    </div>
  );
}

// A titled group of controls: name, hairline, and an optional control on
// the right of the title (a switch that enables the whole group). `cols`
// overrides the inherited column count.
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

// Two small groups side by side, each on a two-column grid.
export function ParamSide({ children }: { children: React.ReactNode }) {
  return <div className="param-side">{children}</div>;
}

// Lays groups out two by two in side-by-side pairs, in order. A last odd
// group takes the left half of its own pair.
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

// The chip in a group's title. The only control a group title carries.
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

// A one-step stepped param as a chip in a group's title: on enables the
// group (Delay's Filter), or flips its mode (Oscillator's Always On).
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

// A group whose controls hide behind its title chip, for groups a node
// shows only on demand (Saturation's Morph, Tone...). The open state is
// UI only: kept per node and title for the session, not persisted.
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

// Two sibling one-step params sharing one cell as a chip pair (Stereo
// Utility's Invert L / Invert R).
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

// Modulation system: one bipolar amount knob per Control edge landing on a
// modulated param's port — additive, summed with the others (and the
// param's own base value) at the live processor, see ModulationRouter.
// Small enough (and specific enough to one edge id) not to share ParamKnob's
// own component, but the same drag-vs-settle shape.
//
// M-MIDI.5: also backs the yellow depth sub-knob for a MIDI Learn mapping
// (MidiMappingAmountRow below) — same component, per the plan's own "same
// visual language... yellow instead of purple, so the two read as distinct
// systems at a glance" instruction. `color`/the three callbacks are what
// make that reuse possible: an edge and a mapping id are different key
// spaces with different backing store actions (setEdgeAmount vs.
// setMidiMappingAmount), so this component itself no longer knows or cares
// which one it's driving.
// One modulation source landing on a param: a Control edge (purple) or a
// MIDI Learn mapping (amber). Both drive the same depth knob; only the
// backing store actions differ.
interface DepthSource {
  key: string;
  amount: number;
  unipolar: boolean;
  color: string;
  onAmountChangeLive: (v: number) => void;
  onAmountCommit: (v: number) => Promise<void>;
  onUnipolarToggle: () => void;
}

// Drag-vs-settle state shared by every depth knob: local value while a drag
// or typed entry is in flight, the store's value otherwise.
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
  return { localAmount, handleChange, handleCommit, valueEdit };
}

function depthLabel(amount: number): string {
  return formatPercent(amount, true);
}

// The full-size depth row: knob, amount, uni/bi chip. Used by the "+N"
// popover listing every source of a param, and by MidiPanel's mapping table.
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

// M-MIDI.5: the yellow depth sub-knob for one MIDI Learn mapping - wraps
// ModulationAmountRow with MidiMappingManager-backed store actions instead
// of Control-edge ones. A thin wrapper, not inlined at ParamKnob's own call
// site, purely so the two variants' store-hook wiring stays as visible/
// greppable as ModulationAmountRow's own edge-bound call site below.
// Exported (M-MIDI.7): MidiPanel.tsx reuses this exact component for the
// depth cell in the mapping panel's table — same amber knob, same
// live-drag/commit wiring, no separate implementation to keep in sync.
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

// Depth row: a param's depth knobs in a line of their own under its dial
// (beside the text on a row knob), never over it. The amount shows on hover
// and while dragging; uni/bi is in the knob's right-click menu. A fourth
// source and beyond collapse into a "+N" badge whose popover lists every
// source.
const DEPTH_ROW_MAX = 3;

function DepthKnob({ source }: { source: DepthSource }) {
  const { localAmount, handleChange, handleCommit, valueEdit } = useDepthAmount(
    source.amount,
    source.onAmountChangeLive,
    source.onAmountCommit
  );
  return (
    <span className="device-node__depth" style={{ "--depth-color": source.color } as React.CSSProperties}>
      <Knob
        value={localAmount}
        min={-1}
        max={1}
        size={14}
        color={source.color}
        defaultValue={0}
        arcOrigin={0}
        onChange={handleChange}
        onCommit={handleCommit}
        onRequestEdit={() => valueEdit.startEdit(localAmount)}
        menuItems={[{ label: source.unipolar ? "Make Bipolar" : "Make Unipolar", onSelect: source.onUnipolarToggle }]}
        onQuickToggle={source.onUnipolarToggle}
      />
      <KnobValueText edit={valueEdit} className="device-node__depth-readout">
        {depthLabel(localAmount)} {source.unipolar ? "uni" : "bi"}
      </KnobValueText>
    </span>
  );
}

function ModDepthRow({ sources }: { sources: DepthSource[] }) {
  // "+N" takes the last slot only when it stands for two or more sources.
  const shown = sources.length > DEPTH_ROW_MAX ? DEPTH_ROW_MAX - 1 : sources.length;
  const extra = sources.length - shown;
  return (
    <span className="device-node__depth-row">
      {sources.slice(0, shown).map((s) => (
        <DepthKnob key={s.key} source={s} />
      ))}
      {extra > 0 && (
        <RadixPopover.Root>
          <RadixPopover.Trigger asChild>
            <button
              type="button"
              className="nodrag device-node__depth-more"
              title="All modulation sources"
              aria-label="All modulation sources"
            >
              +{extra}
            </button>
          </RadixPopover.Trigger>
          <RadixPopover.Portal>
            <RadixPopover.Content side="bottom" sideOffset={6} className="device-node__depth-popover popup-surface">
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
            </RadixPopover.Content>
          </RadixPopover.Portal>
        </RadixPopover.Root>
      )}
    </span>
  );
}

// Overview panel: an icon-only "reveal in graph" button — a small
// right-pointing arrow, no text label, so it costs almost no header width.
// Plain inline SVG rather than a Unicode glyph (this app already has one
// nearby, "▸", used for the breadcrumb separator and GroupNode.tsx's own
// "Enter ▸" button) — same reason App.tsx's own window-control icons
// (Minimize/Maximize/Restore/Close) are hand-drawn SVG instead of Unicode:
// a glyph renders at a slightly different size/baseline across system
// fonts, and a node header packed this tight needs every icon to line up
// exactly. Rendered only inside the Overview (useIsOverview()) — see
// the removed spec 2026-08-28-overview-panel-design (git history)'s "Reveal in
// Graph" section. Exported so GroupNode.tsx/MacroNode.tsx — whose headers
// predate NodeTitle and stay on their own bespoke title markup rather than
// switching onto it — can render the exact same button instead of each
// re-implementing the glyph.
export function RevealButton({ nodeId }: { nodeId: number }) {
  const revealNodeInGraph = useGraphStore((s) => s.revealNodeInGraph);
  return (
    <button
      type="button"
      // stopPropagation: this button always sits inside a node's own
      // header, which itself starts a canvas drag on pointerdown — without
      // this, a click here would also start (and instantly abandon) a drag
      // of the Overview node it's revealing FROM.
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

// Generic node rename: double-click any node's own title bar to rename it,
// backed by the general-purpose renameNode bridge call
// (ProjectController::renameNode). Exported for every bespoke node
// component's own title bar to reuse — GroupNode.tsx and MacroNode.tsx
// predate this and keep their own bespoke title-rename code instead (their
// own kind-specific fallback text, an "Enter ▸" button sharing the same
// row, etc.), so they're deliberately left as-is rather than rewired onto
// this shared component. Mirrors that same local-state-then-commit-on-
// blur/Enter, cancel-on-Escape pattern.
//
// Overview panel: also renders RevealButton (above) as a sibling whenever
// useIsOverview() is true — this is the ONE place that needs wiring for
// every node kind that reuses NodeTitle (nearly all of them; see
// Canvas.tsx's nodeTypes) to get the button for free, no per-renderer
// change needed. GroupNode.tsx/MacroNode.tsx don't reuse NodeTitle
// (bespoke title markup predating this component) and render RevealButton
// directly in their own headers instead.

// Ctrl+R rename (Canvas.tsx): enters edit mode when the store asks this
// node's title to rename. Main canvas only, so the Overview's copy of the
// same node never opens a second field.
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
  // Shown (and what a blank/whitespace-only rename reverts to) whenever
  // `name` is empty — the node kind's own default label.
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

// Exported for PluginDeviceNode.tsx (M5) — identical presentation/wiring for
// both a native node's params and a plugin's macro strip, not worth a second
// copy of the drag-vs-settle logic. Built on the generic Knob primitive
// (ui/src/lib/knob/Knob.tsx) — this is the DAW-parameter-specific wrapper:
// it knows about nodeId/paramId and the store, Knob knows nothing but a
// numeric range and two callbacks.
//
// Modulation system: `stepped`/`mappedControlPort` are optional so every
// existing call site (that hasn't been touched to pass them) keeps
// compiling and behaving exactly as before — a param with neither renders
// identically to the pre-modulation-system ParamKnob.
//
// A stepped param is never just "a knob that snaps" — a knob asks the user
// to drag-and-guess at a discrete choice, which is the wrong control for
// one. Split here by how many steps the range actually spans (rangeEnd -
// rangeStart, since every stepped param here — native or plugin — moves in
// whole-number steps of 1, see ProjectController::buildDescriptor):
// exactly one step (e.g. Sampler's Loop/One-Shot, StereoUtility's Invert
// L/R, LFO's Sync) is really a boolean and gets a checkbox; more than one
// (e.g. Filter's Mode, LFO's Waveform/synced Rate) gets a select. `kind` is
// only used to look up real option labels (steppedOptions, above) — every
// call site that doesn't have a meaningful one (a plugin's own stepped
// param, whose choices this app has no way to know) can omit it and still
// get a working select with numeric labels instead of unlabeled.
// Node grouping: the "grp" button next to "mod" — exposes/un-exposes this
// param as a mirrored knob directly on its parent Group's own box. A
// separate small component (mirrors ModulationAmountRow's precedent just
// above) since it's rendered from all three of ParamKnob's branches below.
// Exported for DelayNode.tsx's combined Division+Mod NoteLengthMenu rows,
// which bypass ParamKnob entirely (a two-param picker) but
// still want the same group-expose affordance every other param gets.
export function GroupExposeButton({
  nodeId,
  paramId,
  exposedToGroup,
  className,
}: {
  nodeId: number;
  paramId: number;
  exposedToGroup: boolean;
  // Placement hook, e.g. ParamKnob's corner slot.
  className?: string;
}) {
  const isOverview = useIsOverview();
  // Overview panel: mirroring a param onto the parent Group's own box adds
  // a new knob to that Group's descriptor — structural, same reason the
  // "mod" chip below is suppressed (see ParamKnob's own comment) — so this
  // button is hidden rather than just disabled, the whole control must be
  // unreachable, not merely inert.
  if (isOverview) return null;
  return (
    <button
      type="button"
      title={exposedToGroup ? "Remove from parent Group's box" : "Expose on parent Group's box"}
      aria-label={exposedToGroup ? "Remove from parent Group's box" : "Expose on parent Group's box"}
      onClick={() => void useGraphStore.getState().exposeGroupParam(nodeId, paramId, !exposedToGroup)}
      className={chipButtonClass(exposedToGroup ? "warn" : "neutral", `chip-button--icon ${className ?? ""}`)}
    >
      {/* Palette.tsx's GroupIcon dashed box, sized for a chip. */}
      <svg viewBox="0 0 16 16" width="11" height="11" aria-hidden fill="none">
        <rect x="1.5" y="1.5" width="13" height="13" rx="1.5" stroke="currentColor" strokeWidth="1.8" strokeDasharray="3 2.2" />
        <circle cx="8" cy="8" r="2" fill="currentColor" />
      </svg>
    </button>
  );
}

// The live post-modulation value, in a pill above a modulated knob's cell.
// Mounted only while the cell is hovered or its knob dragged, so idle knobs
// hold no subscription. Same split the Knob's own modulation dot uses:
// inside a graph canvas it is painted on the live overlay (the span is an
// empty placeholder, hence its fixed width), outside one the text is
// written straight into the span. Neither costs a React render per tick.
function ModulatedValueText({
  modulatedKey,
  format,
  rangeStart,
}: {
  modulatedKey: string;
  format: ParamFormat;
  rangeStart: number;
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
  return <span ref={ref} className="device-node__param-live-pill" />;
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
  // The value a double-click on this knob resets to — Source/Graph/
  // GraphTypes.h's ParamDescriptor::resetValue, set once when the node/
  // plugin param was created and never mutated afterward (unlike `value`,
  // which is this same struct's confusingly-named `defaultValue` field —
  // see that field's own comment). Optional so a call site with no
  // meaningful default (there isn't one today, but the type shouldn't force
  // every future caller to invent one) can just omit it.
  resetValue?: number;
  stepped?: boolean;
  // Mirrors ParamDescriptor::logarithmic (types.ts) — backend-authoritative
  // now, see that field's own comment. Required (not optional) so every
  // call site has to actually thread it through from its own param
  // descriptor rather than silently falling back to some default; there is
  // no such thing as "this param has no opinion" the way resetValue's
  // absence can mean.
  logarithmic: boolean;
  mappedControlPort?: number;
  kind?: string;
  // Node grouping — see GroupExposeButton above. `canExposeToGroup` is the
  // caller's own `data.parentGroupId !== 0` check (this node/Group must
  // itself live inside a group for exposing further up to mean anything);
  // `exposedToGroup` mirrors ParamDescriptor's own flag of the same name.
  exposedToGroup?: boolean;
  canExposeToGroup?: boolean;
  // How the readout shows and types the value (lib/paramFormat.ts).
  // Omitted, it is looked up from `kind` and `name`; pass it when the call
  // site renames the param (Sampler's "Fade In") so the lookup would miss.
  format?: ParamFormat;
  // Visually disables the knob (Knob.tsx's own opacity/no-drag/no-context-
  // menu treatment) and the "mod" toggle beside it, for a param that's
  // rendered but not applicable in the node's current mode (e.g. Sampler's
  // Decay/Sustain/Loop while One-Shot is on). Doesn't touch the value itself —
  // still whatever it was last set to underneath. Omitted (falsy) restores
  // the pre-existing always-enabled behavior.
  disabled?: boolean;
  // The param's Control In port is part of the node itself (a Math input,
  // see Source/Nodes/MathProcessor.h), so the "mod" toggle that would add
  // or remove it is hidden. Wired depth rows still render below the knob.
  fixedModInput?: boolean;
  // "cell": name above, 28px dial, value below (the grid default).
  // "row": 22px dial on the left, name over value on its right, then
  // `trail` (a meter, a button), for a knob that belongs to a list row:
  // a Mixer channel, a Math input. Continuous params only.
  layout?: "cell" | "row";
  trail?: React.ReactNode;
  // A stepped select's column span, when the label-length rule is wrong.
  span?: CellSpan;
}) {
  // Overview panel: gates the "mod" toggle below (creates/removes a
  // Control input port — structural) — see that button's own comment.
  const isOverview = useIsOverview();
  const valueFormat = format ?? paramFormatFor(kind, name);

  // Local state gives instant visual feedback before the round-trip lands.
  // The knob's onChange (continuous while dragging) and a checkbox/select's
  // onChange (a single discrete click) both push straight to the live
  // processor via setParamValueLive — audible in real time — without the
  // cost of a full getGraphState() refetch per interaction; onCommit (once,
  // on release/selection) does the undo-tracked setParamValue commit.
  const [localValue, setLocalValue] = useState(value);
  const [dragging, setDragging] = useState(false);
  const [hovered, setHovered] = useState(false);
  // Actions are read at call time, not subscribed to: ParamKnob renders ~470
  // times on a heavy graph, and one useGraphStore subscription per action per
  // instance meant every store update ran thousands of selectors.
  const graph = useGraphStore.getState;
  const setParamValue = (n: number, p: number, v: number) => graph().setParamValue(n, p, v);
  const setParamValueLive = (n: number, p: number, v: number) => graph().setParamValueLive(n, p, v);

  // M-MIDI.3: MIDI Learn, capture only - right-click "MIDI Learn" on this
  // param's knob/checkbox starts (or, while already listening for THIS
  // param, cancels) a learn session. midiLearnState is global (one session
  // for the whole app, per MidiMappingManager's own scope), so the selector
  // reduces it to a boolean for THIS param: a learn session re-renders only
  // the one knob it targets, not every ParamKnob in the app.
  const isMidiLearningThis = useGraphStore(
    (s) =>
      s.midiLearnState.active && s.midiLearnState.targetNodeId === nodeId && s.midiLearnState.targetParamId === paramId
  );
  const toggleMidiLearn = () => {
    if (isMidiLearningThis) void graph().cancelMidiLearn();
    else void graph().startMidiLearn(nodeId, paramId);
  };

  // Every currently-wired Control edge landing on this param's mapped port,
  // looked up in an index the store keeps per edges array (see
  // edgesTargeting in store.ts) rather than filtering the whole edge list
  // here on every render. The lookup returns a stable array reference, so
  // it is safe as a zustand selector result.
  const modulationEdges = useGraphStore((s) => edgesTargeting(s, nodeId, mappedControlPort));

  // M-MIDI.5: every captured MIDI Learn mapping targeting this exact
  // (nodeId, paramId) - the yellow depth sub-knob's own source list, via the
  // same kind of per-key index as modulationEdges just above. Unlike
  // modulationEdges, this is NOT gated on mappedControlPort - a MIDI
  // mapping bypasses the Control-In-port/edge layer entirely and can target
  // any continuous param directly (see MidiMappingManager.h/GraphModel::
  // MidiModulationRoute's own comments). Computed before the modulation dot
  // below, which needs it as its own second gate.
  const midiMappingsForThisParam = useGraphStore((s) => midiMappingsForParam(s, nodeId, paramId));

  // Modulation system: the key into the live store's modulatedValues channel
  // (pushed by bridge.onModulationUpdate) for this param's post-modulation
  // value - undefined whenever this param isn't a modulation target, so a
  // plain knob subscribes to nothing. The Knob moves its own indicator dot
  // from that key without any React render - see Knob.tsx's modulatedKey.
  //
  // Bugfix (post-M-MIDI.5): gating on mappedControlPort alone missed every
  // MIDI-mapped param, which has no port at all - the backend was already
  // computing and pushing the right value (ProjectController::
  // pollAllNodeState()'s modulation scan, fixed alongside this), but the
  // gate threw it away before the Knob ever saw it, so a MIDI mapping's dot
  // never moved regardless of depth.
  // Arrangement automation: a lane on this knob moves it during playback
  // through the router, so its live dot follows the curve like any
  // modulation. A Group's mirror knob reports its source's lane.
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, paramId, kind === "group"));
  const toggleArrangement = () => void graph().setParamInArrangement(nodeId, paramId, !isAutomated);

  const modulatedKey =
    mappedControlPort === undefined && midiMappingsForThisParam.length === 0 && !isAutomated ? undefined : `${nodeId}:${paramId}`;
  // The live modulated readout only shows while something actually drives
  // this param: an empty Control In port alone has nothing to report.
  const showModulatedValue =
    modulatedKey !== undefined && (modulationEdges.length > 0 || midiMappingsForThisParam.length > 0 || isAutomated);
  // The purple ring's reach below/above base. Follows an amount drag live:
  // setEdgeAmountLive/setMidiMappingAmountLive patch the store per tick.
  const modSpan = useGraphStore(useShallow((s) => modulationSpan(s, modulationEdges, midiMappingsForThisParam)));

  // Adopt external changes (undo/redo, or the store's refresh() echoing back
  // the clamped value from setParamValue) — but only when this control isn't
  // the one currently mid-interaction, or a stray refresh would yank the
  // value out from under the user.
  useEffect(() => {
    if (!dragging) setLocalValue(value);
  }, [value, dragging]);

  // A stepped param can never be a modulation target — GraphModel::
  // setControlTarget rejects it server-side too (continuously modulating a
  // discrete choice is DSP-unstable, see ParamDescriptor::stepped) — so
  // neither branch below needs the mod-toggle button or modulation rows
  // the continuous case renders further down.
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

  // One step with named choices (Gate's Gate/Expander, Compressor's
  // Peak/RMS) reads as a select; one step without names is an on/off switch.
  const knownLabels = kind ? STEPPED_OPTION_LABELS[kind]?.[name] : undefined;
  if (stepped && rangeEnd - rangeStart === 1 && !knownLabels) {
    const on = localValue >= 0.5;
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
          </RadixContextMenu.Content>
        </RadixContextMenu.Portal>
      </RadixContextMenu.Root>
    );
  }

  if (stepped) {
    const options = steppedOptions(kind, name, rangeStart, rangeEnd);
    return (
      <ParamCell name={name} span={span ?? selectSpan(options)} corner={groupCorner}>
        <Select options={options} value={Math.round(localValue)} onChange={commitStep} disabled={disabled} />
      </ParamCell>
    );
  }

  // MidiTranspose's Semitones knob is continuous server-side (rounded to a
  // whole semitone internally — see ProjectController.cpp's own comment on
  // that descriptor) but should only ever be draggable to whole semitones,
  // same "match on name+kind" pattern as the stepped labels above. Rounded
  // here too (not just via Knob's own `step`) so typed "Set Value…" entry
  // quantizes the same way a drag does.
  // The Sequencer's Pitch Mod is the same kind of whole-semitone offset.
  // MidiVelocity's Offset/Min/Max are whole MIDI velocity units the same way.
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
    // Await the undo-tracked commit (bridge.setParam + a full refresh())
    // before clearing `dragging` — clearing it first would let the effect
    // above re-run against the still-stale `value` prop for the instant
    // between commit and refresh landing, which is exactly the "short
    // rollback" flicker this ordering avoids.
    await setParamValue(nodeId, paramId, next);
    setDragging(false);
  };
  const valueEdit = useNumericValueEdit(rangeStart, rangeEnd, handleChange, handleCommit, paramEditScale(valueFormat));

  // Every depth knob of this param: wired Control edges first, then
  // MIDI Learn mappings. Actions are read at call time, as above.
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
  const valueEl = (
    <KnobValueText edit={valueEdit} className="device-node__param-value">
      {formatParamValue(valueFormat, localValue, rangeStart, rangeEnd)}
    </KnobValueText>
  );
  const depthRow = depthSources.length > 0 && <ModDepthRow sources={depthSources} />;

  // A vertical cell: name above, dial, depth knobs, value below. The
  // containers that hold these (.node-box__params, .param-grid) lay them out
  // as a grid. A row puts the dial first, the name/value text beside it and
  // the depth knobs at the end of the line. Name and set value always show;
  // the live value only in a pill above the cell, while hovered or dragged.
  // Hover is tracked only where a pill can show, so sweeping the pointer
  // over plain knobs renders nothing.
  return (
    <div
      className={`device-node__param${isRow ? " device-node__param--row" : ""}`}
      onPointerEnter={showModulatedValue ? () => setHovered(true) : undefined}
      onPointerLeave={hovered ? () => setHovered(false) : undefined}
    >
      {showModulatedValue && modulatedKey !== undefined && (hovered || dragging) && (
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
        <>
          {depthRow}
          {valueEl}
        </>
      )}
      {isRow && trail !== undefined && <div className="device-node__param-trail">{trail}</div>}
      {/* A row has no room under its 22px dial, so the depth knobs line up
          at the end of the knob's line. The trail wraps onto its own line
          below (nodes.css). */}
      {isRow && depthRow}
      {/* Overview panel: creates/removes a Control input port on this
          node — structural, so it's hidden rather than disabled, same
          "must be unreachable, not just inert" reasoning GroupExposeButton
          applies to "grp". An already-wired modulation source (the depth row
          above) still renders and is still fully controllable — only the
          toggle that would ADD or REMOVE one is gone. Corner slot: shown on
          hover of the cell, always while on. */}
      {!isOverview && !fixedModInput && (
        <button
          type="button"
          disabled={disabled}
          title={modInputOn ? "Remove modulation input" : "Add modulation input"}
          aria-label={modInputOn ? "Remove modulation input" : "Add modulation input"}
          onClick={() => void graph().setControlTarget(nodeId, paramId, !modInputOn)}
          className={chipButtonClass(
            modInputOn ? "active" : "neutral",
            `chip-button--icon device-node__param-corner device-node__param-corner--right${modInputOn ? " device-node__param-corner--on" : ""}`
          )}
        >
          {/* Same sine as Palette.tsx's LfoIcon, sized for a chip. */}
          <svg viewBox="0 0 16 16" width="11" height="11" aria-hidden fill="none">
            <path
              d="M1 8 C3 2 5 2 8 8 C11 14 13 14 15 8"
              stroke="currentColor"
              strokeWidth="1.8"
              strokeLinecap="round"
            />
          </svg>
        </button>
      )}
      {groupCorner}
    </div>
  );
}

// Upper bound for a synced Rate's LengthField: the old division table's
// slowest step (16/1 = 64 beats), same as the backend range.
const SYNC_LENGTH_MAX_BEATS = 64;

// A modulator's tempo-synced Rate: one beat length, picked with the same
// Bars.Beat.16th LengthField on LFO, Custom Curve and Noise. Shown in the
// Rate slot in place of the Hz knob while Sync is on, so the two read as
// one control even though they are separate params server-side.
export function SyncLengthRow({
  nodeId,
  param,
  canExposeToGroup,
  min = SIXTEENTH_BEATS,
}: {
  nodeId: number;
  param: ParamDescriptor;
  canExposeToGroup: boolean;
  // Custom Curve's synced Delay/Rise go down to 0, a Rate never does.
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
  // Overview panel: the Overview never renders wires of any kind (see
  // OverviewCanvas.tsx's own top comment), so a port row — Handle plus
  // name — has nothing meaningful to do there. Returns null outright
  // rather than just omitting the Handle: the whole row goes, unlike
  // MidiSwitchNode.tsx's/AudioSwitchNode.tsx's own switch-input row, which
  // keeps its row (manual-select button, weight knob) and hides only the
  // Handle. useIsOverview() has to run before this early return so React's
  // hook order stays identical between the Overview and main canvas.
  const isOverview = useIsOverview();

  // Shift+hover-to-delete preview, occupied-input half (the wire-hover half
  // lives in Canvas.tsx/LevelEdge.tsx) — dropping a new connection onto an
  // already-wired input replaces its existing edge (see store.ts's onConnect
  // hotSwap param), so Shift+hovering that input previews the same fate its
  // current wire would get. The feeding edge is looked up fresh at the
  // moment of each gesture (a plain useGraphStore.getState() read, not a
  // subscription) since this only needs to run when hover/Shift actually
  // change, not re-render this row on every unrelated edge change. A window
  // keydown/keyup pair covers Shift being pressed/released while already
  // hovering stationary (mirroring Canvas.tsx's own shiftDown effect for the
  // wire-hover case) — pointer enter/leave alone would miss that, since the
  // pointer never moves.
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
        // data-port-kind is a debug/styling hook only — the real kind check
        // for a connection drag is Canvas.tsx's isValidConnection, which
        // reads kind off the store's own NodeDescriptor data, not this DOM
        // attribute.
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
