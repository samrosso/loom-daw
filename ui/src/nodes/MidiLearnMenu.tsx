/**
 * Right-click "MIDI Learn" around a chip or chip row, so a param shown as
 * chips instead of a knob/checkbox keeps what ParamKnob's own context menu
 * offers. `className` styles the wrapper div (layout only); the caller owns it.
 */
import type { ReactNode } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useGraphStore } from "@/store";

export function MidiLearnMenu({
  nodeId,
  paramId,
  className,
  children,
}: {
  nodeId: number;
  paramId: number;
  className: string;
  children: ReactNode;
}) {
  const isLearning = useGraphStore(
    (s) =>
      s.midiLearnState.active && s.midiLearnState.targetNodeId === nodeId && s.midiLearnState.targetParamId === paramId
  );
  const toggle = () => {
    const graph = useGraphStore.getState();
    if (isLearning) void graph.cancelMidiLearn();
    else void graph.startMidiLearn(nodeId, paramId);
  };
  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>
        <div className={className}>
          {children}
          {isLearning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
        </div>
      </RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="device-node__context-menu popup-surface popup-menu">
          <RadixContextMenu.Item onSelect={toggle} className="device-node__context-menu-item popup-surface__item">
            {isLearning ? "Cancel MIDI Learn" : "MIDI Learn"}
          </RadixContextMenu.Item>
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}
