/**
 * Endless vertical drags. The native side warps the cursor.
 * This unwraps pointer Y, so callers use `startY - y`.
 *
 * A huge single-event jump is the warp, and dropped.
 */
import { isNativeHost, wrapCursorVertically } from "@/bridge";

// Below half, so page zoom still trips it.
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

  // One native call at a time.
  // Moves skipped meanwhile re-issue after it returns.
  // A pinned cursor sends no further pointer events.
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
