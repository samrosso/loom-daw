import { useCallback, useEffect, useRef } from "react";

export interface PointerDragHandlers {
  onMove: (ev: PointerEvent) => void;
  onUp: (ev: PointerEvent) => void;
  // A cancelled pointer drops the gesture without commit.
  onCancel?: () => void;
}

/** Window-level drag tracking. Returns a stop function. */
export function trackPointerDrag({ onMove, onUp, onCancel }: PointerDragHandlers): () => void {
  function stop() {
    window.removeEventListener("pointermove", onMove);
    window.removeEventListener("pointerup", handleUp);
    window.removeEventListener("pointercancel", handleCancel);
  }
  function handleUp(ev: PointerEvent) {
    stop();
    onUp(ev);
  }
  function handleCancel() {
    stop();
    onCancel?.();
  }
  window.addEventListener("pointermove", onMove);
  window.addEventListener("pointerup", handleUp);
  window.addEventListener("pointercancel", handleCancel);
  return stop;
}

/**
 * One drag at a time per component.
 * Listeners are removed on unmount, without commit.
 */
export function usePointerDrag() {
  const stopRef = useRef<(() => void) | null>(null);
  useEffect(() => () => stopRef.current?.(), []);

  const track = useCallback((handlers: PointerDragHandlers) => {
    stopRef.current?.();
    const stop = trackPointerDrag({
      onMove: handlers.onMove,
      onUp: (ev) => {
        stopRef.current = null;
        handlers.onUp(ev);
      },
      onCancel: () => {
        stopRef.current = null;
        handlers.onCancel?.();
      },
    });
    stopRef.current = stop;
  }, []);

  const active = useCallback(() => stopRef.current !== null, []);
  return { track, active };
}
