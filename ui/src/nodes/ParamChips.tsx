/**
 * Chips bound to params, with right-click MIDI Learn.
 * ParamChips: choice param, option i writes `offset + i`.
 * ParamToggle: 0/1 param.
 */
import { commitParam } from "@/lib/params/commitParam";
import { ChipRadios, chipGroupClass, ToggleChip, type ChipLook } from "@/lib/ChoiceChips";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { cellLabel, ParamCell, type CellSpan } from "@/nodes/DeviceNode";
import { Switch } from "@/lib/Switch";
import type { ParamDescriptor } from "@/types";

export type ParamChipOption = string | { label: string; title?: string };

// Level detector choice, shared by Compressor and Envelope Follower.
export const DETECT_OPTIONS: readonly ParamChipOption[] = ["Peak", "RMS"];

export function ParamChips({
  nodeId,
  param,
  options,
  offset = 0,
  look = "grid",
  cell,
  name = param.name,
  className,
}: {
  nodeId: number;
  param: ParamDescriptor;
  options: readonly ParamChipOption[];
  offset?: number;
  look?: ChipLook;
  // Wraps the chips in a named ParamCell of this span.
  cell?: CellSpan;
  // The cell's name, when not the param's.
  name?: string;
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
  return cell === undefined ? chips : <ParamCell name={name} span={cell}>{chips}</ParamCell>;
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

// A 0/1 param as a named switch cell, like ParamKnob's.
export function ParamSwitch({
  nodeId,
  param,
  name = param.name,
  title,
  disabled,
  onToggle,
}: Omit<ParamToggleProps, "label"> & { name?: string }) {
  const on = param.value >= 0.5 && !disabled;
  return (
    <MidiLearnMenu
      nodeId={nodeId}
      paramId={param.id}
      title={title}
      className={`device-node__param device-node__param--control device-node__param--switch${on ? " device-node__param--on" : ""}`}
    >
      <span className="device-node__param-name">{cellLabel(name)}</span>
      <div className="device-node__param-ctl">
        <Switch
          checked={on}
          disabled={disabled}
          title={title ?? param.name}
          onChange={onToggle ?? ((checked) => void commitParam(nodeId, param.id, checked ? 1 : 0))}
        />
      </div>
      <span className="device-node__param-value">{on ? "On" : "Off"}</span>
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
