/**
 * MIDI Clips node, NodeKind::MidiSwitch.
 * Body is shared with Audio Clips: ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function MidiSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="midi" {...props} />;
}

export const MidiSwitchNode = memo(MidiSwitchNodeImpl);
