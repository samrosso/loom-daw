/**
 * Inline rename field. Enter or blur commits, Escape cancels.
 * `done` stops the following blur finishing twice.
 * onDone gets the raw text, or null on cancel.
 */
import { useEffect, useRef } from "react";

export function RenameInput({
  initial,
  onDone,
  className = "",
  maxLength,
}: {
  initial: string;
  onDone: (value: string | null) => void;
  className?: string;
  maxLength?: number;
}) {
  const ref = useRef<HTMLInputElement>(null);
  const done = useRef(false);
  const finish = (value: string | null) => {
    if (done.current) return;
    done.current = true;
    onDone(value);
  };

  // Deferred a frame, or menu refocus commits immediately.
  useEffect(() => {
    const raf = requestAnimationFrame(() => {
      ref.current?.focus();
      ref.current?.select();
    });
    return () => cancelAnimationFrame(raf);
  }, []);

  return (
    <input
      ref={ref}
      type="text"
      className={`nodrag nowheel ${className}`}
      defaultValue={initial}
      maxLength={maxLength}
      onPointerDown={(e) => e.stopPropagation()}
      onDoubleClick={(e) => e.stopPropagation()}
      onKeyDown={(e) => {
        e.stopPropagation();
        if (e.key === "Enter") finish(e.currentTarget.value);
        else if (e.key === "Escape") finish(null);
      }}
      onKeyUp={(e) => e.stopPropagation()}
      onBlur={(e) => finish(e.target.value)}
    />
  );
}
