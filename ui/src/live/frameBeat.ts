/**
 * frameBeat: the one animation-frame request every live canvas and DOM visual
 * shares, so a 30Hz tick paints all of its layers on the SAME frame and the
 * browser composites once for them, instead of once per layer whose private
 * requestAnimationFrame happened to land on a different frame.
 *
 * A caller asks for a callback on the next beat with `requestBeat(order, cb)`.
 * A beat runs the callbacks in `order` (lowest first), then by the order they
 * were first requested; requesting the same callback twice before the beat
 * runs collapses to one call. A callback that requests during a beat is served
 * on the NEXT beat, as with a plain rAF.
 *
 * The order matters to the Signal Field: it runs last and asks `beatDrew()`
 * whether the overlay or the wires painted on this beat, so a still view's
 * field joins a frame that is being composited anyway.
 *
 * Framework-free, like liveStore.
 */

/** Live DOM visuals (useLive.ts). */
export const BEAT_DOM = 0;
/** The node overlay canvas (LiveOverlay). */
export const BEAT_OVERLAY = 1;
/** The wire glow canvas (LiveWires). */
export const BEAT_WIRES = 2;
/** The Signal Field, which reads `beatDrew()` and so must run after the layers above. */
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

/** Runs `cb` on the next beat, after every callback of a lower `order`. */
export function requestBeat(order: number, cb: () => void): void {
  buckets[order].add(cb);
  if (handle === 0) handle = requestAnimationFrame(runBeat);
}

/** Drops a pending request for `cb`. A no-op when it is not pending. */
export function cancelBeat(order: number, cb: () => void): void {
  buckets[order].delete(cb);
}

/** A canvas layer calls this when it actually painted, so later layers can follow it. */
export function markBeatDrew(): void {
  drew = true;
}

/** True when a layer painted earlier on the beat now running. */
export function beatDrew(): boolean {
  return drew;
}
