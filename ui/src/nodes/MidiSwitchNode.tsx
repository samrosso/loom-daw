/**
 * The MIDI Clips node (NodeKind::MidiSwitch, Source/Nodes/
 * MidiSwitchProcessor.h): several MIDI inputs, only one passed through at a
 * time. Its whole body is shared with the Audio Clips node; see
 * nodes/clips/ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function MidiSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="midi" {...props} />;
}

export const MidiSwitchNode = memo(MidiSwitchNodeImpl);
