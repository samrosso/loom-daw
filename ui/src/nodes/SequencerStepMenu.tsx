/**
 * Right-click step menu for the node lane and the panel.
 * The target is recorded on the right button's pointerdown.
 */
import type { ReactNode } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { CONDITION_LABELS, isTied } from "@/nodes/sequencerShared";
import { ROW_LABELS, ROW_SPECS } from "@/nodes/sequencerEdit";
import type { StepGestures } from "@/nodes/useStepGestures";
import type { MidiNoteDescriptor } from "@/types";

const ITEM = "knob__menu-item popup-surface__item";

export function SequencerStepMenu({
  gestures,
  note,
  children,
}: {
  gestures: StepGestures;
  // The target step's note, if lit.
  note: MidiNoteDescriptor | undefined;
  children: ReactNode;
}) {
  const target = gestures.menuTarget;
  const row = target?.row ?? "gate";
  const lit = note !== undefined;
  const tied = isTied(note);
  const valueRow = row === "gate" ? null : row;
  const current = valueRow && target ? gestures.storedValue(valueRow, target.step) : null;

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>{children}</RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="knob__menu popup-surface popup-menu" onCloseAutoFocus={(e) => e.preventDefault()}>
          {valueRow && target && (
            <>
              <RadixContextMenu.Item disabled={!lit} onSelect={() => gestures.startEdit(target)} className={ITEM}>
                Set {ROW_LABELS[valueRow]}…
              </RadixContextMenu.Item>
              <RadixContextMenu.Item
                disabled={!lit}
                onSelect={() => gestures.setValues(valueRow, new Map([[target.step, ROW_SPECS[valueRow].defaultValue]]))}
                className={ITEM}
              >
                Reset step
              </RadixContextMenu.Item>
              <RadixContextMenu.Item onSelect={() => gestures.resetRow(valueRow)} className={ITEM}>
                Reset {ROW_LABELS[valueRow]} row
              </RadixContextMenu.Item>
            </>
          )}
          {valueRow === "condition" && lit && target && (
            <>
              <RadixContextMenu.Separator className="context-menu__separator" />
              {CONDITION_LABELS.map((label, value) => (
                <RadixContextMenu.Item key={label} onSelect={() => gestures.setValues("condition", new Map([[target.step, value]]))} className={ITEM}>
                  {current === value ? `${label} ✓` : label}
                </RadixContextMenu.Item>
              ))}
            </>
          )}
          {lit && target && (
            <>
              {valueRow && <RadixContextMenu.Separator className="context-menu__separator" />}
              <RadixContextMenu.Item
                disabled={!tied && !gestures.canTie(target.step)}
                onSelect={() => gestures.toggleTieAt(target.step)}
                className={ITEM}
              >
                {tied ? "Untie" : `Tie into step ${target.step + 2}`}
              </RadixContextMenu.Item>
            </>
          )}
          {!lit && row === "gate" && (
            <RadixContextMenu.Item disabled className={ITEM}>
              Step {(target?.step ?? 0) + 1} is a rest
            </RadixContextMenu.Item>
          )}
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}
