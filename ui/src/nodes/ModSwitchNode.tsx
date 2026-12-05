/**
 * Mod Clips node, AudioSwitch in Control mode.
 * Body is shared: ClipsNodeBody.tsx.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import type { LoomNode } from "@/store";
import { ClipsNodeBody } from "@/nodes/clips/ClipsNodeBody";

function ModSwitchNodeImpl(props: NodeProps<LoomNode>) {
  return <ClipsNodeBody kind="mod" {...props} />;
}

export const ModSwitchNode = memo(ModSwitchNodeImpl);
