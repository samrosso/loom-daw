/**
 * ChoiceChips bound to a choice param, with right-click MIDI Learn.
 * Option i writes value `offset + i`.
 */
import { commitParam } from "@/lib/params/commitParam";
import { ChipRadios, chipGroupClass, type ChipLook } from "@/lib/ChoiceChips";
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
