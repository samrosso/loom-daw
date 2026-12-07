/**
 * Right-click "MIDI Learn" for chip params.
 * `className` styles the wrapper, for layout only.
 */
import type { HTMLAttributes, ReactNode } from "react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useGraphStore } from "@/store";

export function MidiLearnMenu({
  nodeId,
  paramId,
  className,
  children,
  ...rest
}: {
  nodeId: number;
  paramId: number;
  className: string;
  children: ReactNode;
} & Omit<HTMLAttributes<HTMLDivElement>, "className" | "children">) {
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
        <div {...rest} className={className}>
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
