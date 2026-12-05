/**
 * One animation frame shared by live canvas and DOM visuals.
 * All layers paint together, so the browser composites once.
 *
 * `requestBeat(order, cb)` runs callbacks lowest `order` first.
 * A repeat request before the beat collapses to one call.
 * A request made during a beat runs on the next.
 * The Signal Field runs last and reads `beatDrew()`.
 * Framework-free, like liveStore.
 */

/** Live DOM visuals. */
export const BEAT_DOM = 0;
/** The node overlay canvas. */
export const BEAT_OVERLAY = 1;
/** The wire glow canvas. */
export const BEAT_WIRES = 2;
/** The Signal Field. It reads `beatDrew()`, so it runs last. */
export const BEAT_FIELD = 3;

const buckets: Array<Set<() => void>> = [new Set(), new Set(), new Set(), new Set()];
let handle = 0;
let drew = false;

function runBeat(): void {
  handle = 0;
  drew = false;
  // Copy first: a callback may request work for the NEXT beat.
  const batch: Array<Array<() => void>> = [];
  for (const bucket of buckets) {
    batch.push(Array.from(bucket));
    bucket.clear();
  }
  for (const callbacks of batch) {
    for (const cb of callbacks) {
      try {
        cb();
      } catch (err) {
        // One visual throwing must not freeze the rest.
        console.error("live frame callback threw", err);
      }
    }
  }
}

/** Runs `cb` next beat, after all lower `order` callbacks. */
export function requestBeat(order: number, cb: () => void): void {
  buckets[order].add(cb);
  if (handle === 0) handle = requestAnimationFrame(runBeat);
}

/** Drops a pending request for `cb`. A no-op when it is not pending. */
export function cancelBeat(order: number, cb: () => void): void {
  buckets[order].delete(cb);
}

/** Layers call this when they paint, for later layers. */
export function markBeatDrew(): void {
  drew = true;
}

/** True when an earlier layer painted this beat. */
export function beatDrew(): boolean {
  return drew;
}
