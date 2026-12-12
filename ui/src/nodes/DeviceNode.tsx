/**
 * Generic node for plain ports+params kinds.
 * Data-driven from the NodeDescriptor.
 * Registered per kind in Canvas.tsx nodeTypes.
 * Bespoke nodes still share ParamKnob and PortRow.
 */
import { memo, useCallback, useEffect, useRef, useState } from "react";
import { Handle, Position, useNodeId, type NodeProps } from "@xyflow/react";
import * as Menu from "@/lib/ContextMenu";
import * as RadixPopover from "@radix-ui/react-popover";
import { DismissiblePopoverContent } from "@/lib/DismissiblePopoverContent";
import { useShallow } from "zustand/react/shallow";
import {
  useGraphStore,
  edgesTargeting,
  isParamAutomated,
  midiMappingsForParam,
  modulationSpan,
  paramOptions,
  type LoomNode,
} from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { Knob, KnobValueText, useNumericValueEdit } from "@/lib/knob/Knob";
import { Switch } from "@/lib/Switch";
import { ToggleChip } from "@/lib/ChoiceChips";
import { Select, SelectStepperContext, type SelectOption } from "@/lib/Select";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import { PORT_COLORS } from "@/lib/portColors";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RenameInput } from "@/lib/RenameInput";
import { useIsOverview } from "@/OverviewContext";
import { formatParamValue, paramEditScale, paramFormatFor, type ParamFormat } from "@/lib/paramFormat";
import { formatPercent } from "@/lib/format";
import { liveStore } from "@/live/liveStore";
import { useLiveEffect, useLiveValue } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { drawTextIn } from "@/live/overlay/slotStyle";
import { portsByDirection } from "@/lib/ports";
import type { ParamDescriptor, PortDescriptor } from "@/types";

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
  chord: "Chord",
  midiTranspose: "MIDI Transpose",
  midiVelocity: "MIDI Velocity",
  stereosplitter: "Stereo Splitter",
  stereomerger: "Stereo Merger",
  fade: "Fade",
  input: "Input",
  feedbackDelay: "Feedback Delay",
};

// Labels come from C++ ParamOptionLabels.cpp.
// Without them, choices show raw integers.
function optionText(options: readonly string[], value: number, rangeStart: number): string {
  return options[Math.round(value) - rangeStart] ?? String(Math.round(value));
}

function steppedOptions(known: readonly string[] | undefined, rangeStart: number, rangeEnd: number): SelectOption[] {
  const count = Math.round(rangeEnd - rangeStart) + 1;
  return Array.from({ length: count }, (_, i) => {
    const value = rangeStart + i;
    const label = known?.[i] ?? String(value);
    // Drop "/oct" so it fits one column.
    const short = label.endsWith(" dB/oct") ? label.slice(0, -4) : undefined;
    return { value, label, short };
  });
}

// Node control grid: name, control, value lines.
// All controls share this anatomy, so rows align.
// Column count comes from --param-cols in nodes.css.

export type CellSpan = 1 | 2 | "full";

// Short names for cells that fit ten capitals.
// The tooltip keeps the full name.
const CELL_LABELS: Record<string, string> = {
  "Panic on Stop": "Panic",
  Thru: "Monitor",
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
      <div className="device-node__param-ctl">
        <SelectStepperContext value={true}>{children}</SelectStepperContext>
      </div>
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
        <ToggleChip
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
  const shownName = name?.trim() || fallback;
  useNodeRenameRequest(nodeId, useCallback(() => setIsEditing(true), []));

  function finishRename(value: string | null) {
    setIsEditing(false);
    const trimmed = value?.trim();
    if (trimmed && trimmed !== name) void renameNode(nodeId, trimmed);
  }

  if (isEditing) {
    return (
      <>
        <RenameInput
          className={`device-node__title-input truncate-fill ${className}`}
          initial={shownName}
          onDone={finishRename}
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
        {shownName}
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
  options,
  className = "device-node__param-live-pill",
}: {
  modulatedKey: string;
  format: ParamFormat;
  rangeStart: number;
  options?: readonly string[];
  className?: string;
}) {
  const ref = useRef<HTMLSpanElement>(null);
  const textOf = (v: number | undefined) =>
    v === undefined ? "" : options ? optionText(options, v, rangeStart) : formatParamValue(format, v, rangeStart);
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
  quantized,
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
  // A stepped param that takes cables: a snapping knob.
  quantized?: boolean;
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
  // Mirrors carry their source kind, so always follow.
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, paramId, true));
  const options = useGraphStore((s) => (stepped ? paramOptions(s.nodes, nodeId, paramId) : undefined));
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
    (kind === "sampler" && (name === "Root" || name === "Bend Range" || name === "Voices" || name === "Key Low" || name === "Key High")) ||
    (kind === "drumSynth" && (name === "Root" || name === "Bend Range" || name === "Voices" || name === "Bursts" || name === "Choke Note")) ||
    (kind === "chord" && (name === "Center" || name === "Seed")) ||
    !!quantized;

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

  // Stepped selects are never modulation targets.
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
    await commitParam(nodeId, paramId, v);
  };
  const liveStep = useLiveValue("modulatedValues", stepped && isAutomated ? `${nodeId}:${paramId}` : undefined);
  const shownStep = liveStep ?? localValue;
  const arrangementItem = (
    <Menu.Item onSelect={toggleArrangement}>{isAutomated ? "Remove from Arrangement" : "Add to Arrangement"}</Menu.Item>
  );

  // One named step reads as a select.
  if (stepped && !quantized && rangeEnd - rangeStart === 1 && !options) {
    const on = shownStep >= 0.5;
    return (
      <Menu.Root>
        <Menu.Trigger asChild>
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
        </Menu.Trigger>
        <Menu.Content>
          <Menu.Item onSelect={toggleMidiLearn}>{isMidiLearningThis ? "Cancel MIDI Learn" : "MIDI Learn"}</Menu.Item>
          {arrangementItem}
        </Menu.Content>
      </Menu.Root>
    );
  }

  if (stepped && !quantized) {
    const choices = steppedOptions(options, rangeStart, rangeEnd);
    const cell = (
      <ParamCell name={name} span={span} corner={groupCorner}>
        <Select options={choices} value={Math.round(shownStep)} onChange={commitStep} disabled={disabled} />
      </ParamCell>
    );
    if (arrangementItem === null) return cell;
    return (
      <Menu.Root>
        <Menu.Trigger asChild>{cell}</Menu.Trigger>
        <Menu.Content>{arrangementItem}</Menu.Content>
      </Menu.Root>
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
      options={options}
      className="device-node__param-value device-node__param-value--live"
    />
  ) : (
    <KnobValueText edit={valueEdit} className="device-node__param-value">
      {options
        ? optionText(options, localValue, rangeStart)
        : isIntegerKnob && valueFormat === "number"
        ? String(Math.round(localValue))
        : formatParamValue(valueFormat, localValue, rangeStart, rangeEnd)}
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
        <ModulatedValueText modulatedKey={modulatedKey} format={valueFormat} rangeStart={rangeStart} options={options} />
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
                quantized={p.quantized}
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
