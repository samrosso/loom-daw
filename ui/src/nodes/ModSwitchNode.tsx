/**
 * The Mod Clips node (NodeKind::ModSwitch, Source/Nodes/
 * AudioSwitchProcessor.h in its Control signal mode): several modulation
 * inputs, one output that glides between them. Its whole body is shared
 * with the Audio and MIDI Clips nodes; see nodes/clips/ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function ModSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="mod" {...props} />;
}

export const ModSwitchNode = memo(ModSwitchNodeImpl);
