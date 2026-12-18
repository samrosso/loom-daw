/**
 * Right-click step menu for the node lane and the panel.
 * The target is recorded on the right button's pointerdown.
 */
import type { ReactNode } from "react";
import * as Menu from "@/lib/ContextMenu";
import { CONDITION_LABELS, isTied } from "@/nodes/sequencerShared";
import { ROW_LABELS, ROW_SPECS } from "@/nodes/sequencerEdit";
import type { StepGestures } from "@/nodes/useStepGestures";
import type { MidiNoteDescriptor } from "@/types";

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
    <Menu.Root>
      <Menu.Trigger asChild>{children}</Menu.Trigger>
      <Menu.Content onCloseAutoFocus={Menu.keepFocus}>
        {valueRow && target && (
          <>
            <Menu.Item disabled={!lit} onSelect={() => gestures.startEdit(target)}>
              Set {ROW_LABELS[valueRow]}…
            </Menu.Item>
            <Menu.Item
              disabled={!lit}
              onSelect={() => gestures.setValues(valueRow, new Map([[target.step, ROW_SPECS[valueRow].defaultValue]]))}
            >
              Reset step
            </Menu.Item>
            <Menu.Item onSelect={() => gestures.resetRow(valueRow)}>Reset {ROW_LABELS[valueRow]} row</Menu.Item>
          </>
        )}
        {valueRow === "condition" && lit && target && (
          <>
            <Menu.Separator />
            {CONDITION_LABELS.map((label, value) => (
              <Menu.Item key={label} onSelect={() => gestures.setValues("condition", new Map([[target.step, value]]))}>
                {current === value ? `${label} ✓` : label}
              </Menu.Item>
            ))}
          </>
        )}
        {lit && target && (
          <>
            {valueRow && <Menu.Separator />}
            <Menu.Item disabled={!tied && !gestures.canTie(target.step)} onSelect={() => gestures.toggleTieAt(target.step)}>
              {tied ? "Untie" : `Tie into step ${target.step + 2}`}
            </Menu.Item>
          </>
        )}
        {!lit && row === "gate" && <Menu.Item disabled>Step {(target?.step ?? 0) + 1} is a rest</Menu.Item>}
      </Menu.Content>
    </Menu.Root>
  );
}
