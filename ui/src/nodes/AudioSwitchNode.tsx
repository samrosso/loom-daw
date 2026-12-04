/**
 * Audio Clips node, NodeKind::AudioSwitch.
 * Body is shared with MIDI Clips: ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function AudioSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="audio" {...props} />;
}

export const AudioSwitchNode = memo(AudioSwitchNodeImpl);
