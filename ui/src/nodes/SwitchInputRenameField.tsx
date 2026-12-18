/**
 * Inline rename for one Clips input.
 * An empty name restores the backend default.
 */
import { useGraphStore } from "@/store";
import { RenameInput } from "@/lib/RenameInput";

export function SwitchInputRenameField({
  nodeId,
  portId,
  name,
  className,
  onDone,
}: {
  nodeId: number;
  portId: number;
  name: string;
  className: string;
  onDone: () => void;
}) {
  const renameSwitchInput = useGraphStore((s) => s.renameSwitchInput);
  return (
    <RenameInput
      className={className}
      initial={name}
      maxLength={64}
      onDone={(value) => {
        const trimmed = value?.trim();
        if (trimmed !== undefined && trimmed !== name) void renameSwitchInput(nodeId, portId, trimmed);
        onDone();
      }}
    />
  );
}
