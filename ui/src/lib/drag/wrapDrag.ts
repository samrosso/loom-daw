/**
 * Endless vertical value drags. While a knob-style drag is active, the
 * native side warps the cursor from one vertical screen edge to the other
 * (WindowBridge::handleWrapCursorVertically), so the drag never stalls at
 * the border. This tracker turns the raw, wrapping pointer Y into an
 * unwrapped one, so callers keep their usual `startY - y` math.
 *
 * The warp shows up as one pointer event whose Y jumps by nearly a whole
 * screen height. No real hand moves half a screen between two pointer
 * events, so any jump that large is treated as the warp and dropped.
 */
import { isNativeHost, wrapCursorVertically } from "@/bridge";

// Fraction of the screen height a single-event jump must exceed to count as
// a warp. Below half, so page zoom shrinking the jump in CSS px still trips it.
const WARP_JUMP_FRACTION = 0.4;

export class VerticalWrapDrag {
  private lastRawY: number;
  private unwrappedY: number;
  private inFlight = false;
  private pending = false;
  private ended = false;

  constructor(clientY: number) {
    this.lastRawY = clientY;
    this.unwrappedY = clientY;
  }

  /** Feeds one pointer event; returns the unwrapped client Y. */
  update(clientY: number): number {
    const delta = clientY - this.lastRawY;
    this.lastRawY = clientY;
    if (Math.abs(delta) < window.screen.height * WARP_JUMP_FRACTION) this.unwrappedY += delta;
    this.requestWrap();
    return this.unwrappedY;
  }

  /** Call on release: stops any queued warp from firing after the drag. */
  end() {
    this.ended = true;
  }

  // One native call at a time, so a pointermove burst does not queue a pile
  // of them. The native side decides whether the cursor is at an edge. A
  // move skipped while a call is in flight re-issues once it returns: a
  // cursor pinned against the edge sends no further pointer events.
  private requestWrap() {
    if (this.ended || !isNativeHost()) return;
    if (this.inFlight) {
      this.pending = true;
      return;
    }
    this.inFlight = true;
    this.pending = false;
    wrapCursorVertically()
      .catch(() => false)
      .finally(() => {
        this.inFlight = false;
        if (this.pending) this.requestWrap();
      });
  }
}
