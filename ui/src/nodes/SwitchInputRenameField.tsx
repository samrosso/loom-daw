/**
 * Inline rename field for one MIDI/Audio Clips input, opened from the row's
 * right-click "Rename" item. Enter or blur commits, Escape cancels. An empty
 * name is sent as-is: the backend (ProjectController::renameSwitchInput)
 * restores the default "MIDI In N"/"Audio In N" for it.
 */
import { useEffect, useRef, useState } from "react";
import { useGraphStore } from "@/store";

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
  const [value, setValue] = useState(name);
  const inputRef = useRef<HTMLInputElement>(null);
  const finished = useRef(false);

  // Deferred one frame: the context menu closing hands focus back to its
  // trigger, which would blur and commit the field straight away.
  useEffect(() => {
    const raf = requestAnimationFrame(() => {
      inputRef.current?.focus();
      inputRef.current?.select();
    });
    return () => cancelAnimationFrame(raf);
  }, []);

  function finish(commit: boolean) {
    if (finished.current) return;
    finished.current = true;
    const trimmed = value.trim();
    if (commit && trimmed !== name) void renameSwitchInput(nodeId, portId, trimmed);
    onDone();
  }

  return (
    <input
      ref={inputRef}
      type="text"
      maxLength={64}
      className={`nodrag nowheel ${className}`}
      value={value}
      onChange={(e) => setValue(e.target.value)}
      onBlur={() => finish(true)}
      onKeyDown={(e) => {
        e.stopPropagation();
        if (e.key === "Enter") finish(true);
        if (e.key === "Escape") finish(false);
      }}
      onPointerDown={(e) => e.stopPropagation()}
    />
  );
}
