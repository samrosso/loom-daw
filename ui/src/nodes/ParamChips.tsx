/**
 * Chips bound to params, with right-click MIDI Learn.
 * ParamChips: choice param, option i writes `offset + i`.
 * ParamToggle: 0/1 param.
 */
import { commitParam } from "@/lib/params/commitParam";
import { ChipRadios, chipGroupClass, ToggleChip, type ChipLook } from "@/lib/ChoiceChips";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { ParamCell, type CellSpan } from "@/nodes/DeviceNode";
import type { ParamDescriptor } from "@/types";

export type ParamChipOption = string | { label: string; title?: string };

export function ParamChips({
  nodeId,
  param,
  options,
  offset = 0,
  look = "grid",
  cell,
  className,
}: {
  nodeId: number;
  param: ParamDescriptor;
  options: readonly ParamChipOption[];
  offset?: number;
  look?: ChipLook;
  // Wraps the chips in a named ParamCell of this span.
  cell?: CellSpan;
  className?: string;
}) {
  const chips = (
    <MidiLearnMenu
      nodeId={nodeId}
      paramId={param.id}
      className={chipGroupClass(look, className)}
      role="radiogroup"
      aria-label={param.name}
    >
      <ChipRadios
        options={options.map((o, i) => (typeof o === "string" ? { value: i, label: o } : { ...o, value: i }))}
        value={Math.round(param.value) - offset}
        onChange={(i) => commitParam(nodeId, param.id, i + offset)}
      />
    </MidiLearnMenu>
  );
  return cell === undefined ? chips : <ParamCell name={param.name} span={cell}>{chips}</ParamCell>;
}

export interface ParamToggleProps {
  nodeId: number;
  param: ParamDescriptor;
  label: string;
  title?: string;
  disabled?: boolean;
  // Replaces the plain 0/1 flip.
  onToggle?: () => void;
}

// A 0/1 param as one chip. Group titles shrink it.
export function ParamToggle({ nodeId, param, label, title, disabled, onToggle }: ParamToggleProps) {
  const on = param.value >= 0.5;
  return (
    <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="param-toggle">
      <ToggleChip
        on={on}
        label={label}
        title={title}
        disabled={disabled}
        onClick={onToggle ?? (() => commitParam(nodeId, param.id, on ? 0 : 1))}
      />
    </MidiLearnMenu>
  );
}

// Several 0/1 params joined in one named cell.
export function ParamToggles({
  nodeId,
  name,
  toggles,
  cell = 1,
}: {
  nodeId: number;
  name: string;
  toggles: readonly Omit<ParamToggleProps, "nodeId">[];
  cell?: CellSpan;
}) {
  return (
    <ParamCell name={name} span={cell}>
      <div className="chip-segment chip-segment--toggles">
        {toggles.map((t) => (
          <ParamToggle key={t.param.id} nodeId={nodeId} title={t.param.name} {...t} />
        ))}
      </div>
    </ParamCell>
  );
}
