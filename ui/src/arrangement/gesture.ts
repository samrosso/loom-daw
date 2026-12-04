/**
 * The Arrangement panel's one pointer-gesture primitive, shared by the
 * timeline and the automation clip editor.
 */
const DRAG_THRESHOLD_PX = 3;

/**
 * Starts a pointer gesture that only counts as a drag past a small
 * threshold. `onMove` gets the horizontal and vertical travel in px.
 *
 * The gesture ends exactly once, on its own pointer's release or on a
 * pointercancel (the browser took the pointer, e.g. for a native drag or a
 * lost window). Without the cancel the window listeners would outlive the
 * press and keep dragging on a bare hover until the next click. Other
 * pointers (a second touch, a pen) are ignored.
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
 * A drag's repeat guard: true when `key` differs from the last call's.
 * Every arrangement edit deep-copies the whole arrangement, so a
 * pointermove that lands on the same snapped target skips that copy and
 * the re-render it would trigger. The first call is always true.
 */
export function changeGuard(): (key: string | number) => boolean {
  let last: string | number | undefined;
  return (key) => {
    if (key === last) return false;
    last = key;
    return true;
  };
}
