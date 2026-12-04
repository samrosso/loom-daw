/**
 * The Audio Clips node (NodeKind::AudioSwitch, Source/Nodes/
 * AudioSwitchProcessor.h): several audio inputs, one crossfaded output.
 * Its whole body is shared with the MIDI Clips node; see
 * nodes/clips/ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function AudioSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="audio" {...props} />;
}

export const AudioSwitchNode = memo(AudioSwitchNodeImpl);
