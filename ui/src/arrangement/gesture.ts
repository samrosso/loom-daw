/** The Arrangement's one pointer gesture primitive. */
const DRAG_THRESHOLD_PX = 3;

/**
 * A drag counts only past a small threshold.
 * Ends once, on release or pointercancel.
 * Without cancel, listeners would keep dragging on hover.
 * Other pointers are ignored.
 */
export function beginGesture(
  e: React.PointerEvent,
  onMove: (dx: number, dy: number, ev: PointerEvent) => void,
  onEnd: (dragged: boolean, ev: PointerEvent) => void
) {
  const pointerId = e.pointerId;
  const startX = e.clientX;
  const startY = e.clientY;
  let dragged = false;

  function move(ev: PointerEvent) {
    if (ev.pointerId !== pointerId) return;
    const dx = ev.clientX - startX;
    const dy = ev.clientY - startY;
    if (!dragged && dx * dx + dy * dy < DRAG_THRESHOLD_PX * DRAG_THRESHOLD_PX) return;
    dragged = true;
    onMove(dx, dy, ev);
  }

  function up(ev: PointerEvent) {
    if (ev.pointerId !== pointerId) return;
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", up);
    window.removeEventListener("pointercancel", up);
    onEnd(dragged, ev);
  }

  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", up);
  window.addEventListener("pointercancel", up);
}

/**
 * True when `key` changes. Edits deep copy everything.
 * So skip moves landing on the same snap.
 */
export function changeGuard(): (key: string | number) => boolean {
  let last: string | number | undefined;
  return (key) => {
    if (key === last) return false;
    last = key;
    return true;
  };
}
