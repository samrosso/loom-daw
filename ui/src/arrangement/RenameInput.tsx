/**
 * The inline rename field of the Arrangement panel and the Audio Loop
 * editor: clips, markers and tracks. Enter or blur commits, Escape
 * cancels. `done` keeps the blur that follows Enter or Escape from
 * finishing a second time.
 */
import { useRef } from "react";

export function RenameInput({ initial, onDone }: { initial: string; onDone: (value: string | null) => void }) {
  const done = useRef(false);
  const finish = (value: string | null) => {
    if (done.current) return;
    done.current = true;
    onDone(value);
  };
  return (
    <input
      className="field-input arrangement-rename"
      autoFocus
      defaultValue={initial}
      onFocus={(e) => e.currentTarget.select()}
      onPointerDown={(e) => e.stopPropagation()}
      onDoubleClick={(e) => e.stopPropagation()}
      onKeyDown={(e) => {
        e.stopPropagation();
        if (e.key === "Enter") finish((e.target as HTMLInputElement).value);
        else if (e.key === "Escape") finish(null);
      }}
      onBlur={(e) => finish(e.target.value)}
    />
  );
}
