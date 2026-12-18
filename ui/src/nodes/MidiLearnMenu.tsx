/**
 * Right-click "MIDI Learn" for chip params.
 * `className` styles the wrapper, for layout only.
 */
import type { HTMLAttributes, ReactNode } from "react";
import * as Menu from "@/lib/ContextMenu";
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
    <Menu.Root>
      <Menu.Trigger asChild>
        <div {...rest} className={className}>
          {children}
          {isLearning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
        </div>
      </Menu.Trigger>
      <Menu.Content>
        <Menu.Item onSelect={toggle}>{isLearning ? "Cancel MIDI Learn" : "MIDI Learn"}</Menu.Item>
      </Menu.Content>
    </Menu.Root>
  );
}
