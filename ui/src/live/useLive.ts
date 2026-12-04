/**
 * React bindings for liveStore.
 * An `undefined` key subscribes to nothing and costs nothing.
 */
import { useCallback, useLayoutEffect, useRef, useSyncExternalStore } from "react";
import { liveStore, type LiveChannel, type LiveKey, type LiveValue } from "@/live/liveStore";
import { BEAT_DOM, cancelBeat, requestBeat } from "@/live/frameBeat";

const NOOP_UNSUBSCRIBE = () => {};

// One shared frame for all live visuals, see frameBeat.ts.
// Queueing one function twice before it runs calls it once.
function queueFrame(cb: () => void): void {
  requestBeat(BEAT_DOM, cb);
}

function cancelFrame(cb: () => void): void {
  cancelBeat(BEAT_DOM, cb);
}

/**
 * One key's live value, re-rendering only when it changes.
 * `fallback` applies outside the store, so literals are safe.
 */
export function useLiveValue<C extends LiveChannel, F = undefined>(
  channel: C,
  key: LiveKey<C> | undefined,
  fallback?: F
): LiveValue<C> | F {
  const subscribe = useCallback(
    (onChange: () => void) =>
      key === undefined ? NOOP_UNSUBSCRIBE : liveStore.subscribe(channel, key, onChange),
    [channel, key]
  );
  const getSnapshot = useCallback(
    () => (key === undefined ? undefined : liveStore.get(channel, key)),
    [channel, key]
  );
  const value = useSyncExternalStore(subscribe, getSnapshot);
  return value === undefined ? (fallback as F) : value;
}

/**
 * Re-renders only when `select(value)` changes under `isEqual`.
 * Watch rare fields here. Read per tick fields through useLiveEffect.
 *
 * `select` and `isEqual` need no memoizing.
 * `select` returns a primitive or a fresh small object.
 * It never mutates its input.
 */
export function useLiveSelector<C extends LiveChannel, S>(
  channel: C,
  key: LiveKey<C> | undefined,
  select: (value: LiveValue<C> | undefined) => S,
  isEqual: (a: S, b: S) => boolean = Object.is
): S {
  const selectRef = useRef(select);
  const equalRef = useRef(isEqual);
  selectRef.current = select;
  equalRef.current = isEqual;
  // `select` is in the cache key. It may close over props.
  // Those must apply even while the live value stands still.
  const cache = useRef<{ source: unknown; select: typeof select; out: S } | null>(null);

  const subscribe = useCallback(
    (onChange: () => void) =>
      key === undefined ? NOOP_UNSUBSCRIBE : liveStore.subscribe(channel, key, onChange),
    [channel, key]
  );
  const getSnapshot = useCallback((): S => {
    const source = key === undefined ? undefined : liveStore.get(channel, key);
    const selectNow = selectRef.current;
    const cached = cache.current;
    if (cached !== null && cached.source === source && cached.select === selectNow) return cached.out;
    const out = selectNow(source);
    if (cached !== null && equalRef.current(cached.out, out)) {
      cache.current = { source, select: selectNow, out: cached.out };
      return cached.out;
    }
    cache.current = { source, select: selectNow, out };
    return out;
  }, [channel, key]);
  return useSyncExternalStore(subscribe, getSnapshot);
}

/** One channel/key pair to watch. A `key` of undefined means "nothing". */
export interface LiveSource {
  channel: LiveChannel;
  key: string | number | undefined;
}

/**
 * Runs `draw()` at most once per frame after `sources` change.
 * No React render. `draw` reads liveStore.get itself.
 * Keep hold and ballistics in refs, not state.
 *
 * `draw` also runs on mount, in a layout effect.
 * The returned function redraws now, for prop changes.
 * `onData` runs synchronously on every change, even dropped frames.
 * Keep it to cheap bookkeeping. DOM writes belong in `draw`.
 */
export function useLiveFrame(sources: readonly LiveSource[], draw: () => void, onData?: () => void): () => void {
  const drawRef = useRef(draw);
  drawRef.current = draw;
  const onDataRef = useRef(onData);
  onDataRef.current = onData;
  const redraw = useCallback(() => drawRef.current(), []);

  // Usually rebuilt each render. Only content matters.
  const sourcesKey = sources.map((s) => `${s.channel}:${s.key ?? ""}`).join("|");
  const sourcesRef = useRef(sources);
  sourcesRef.current = sources;

  useLayoutEffect(() => {
    const tick = () => drawRef.current();
    const onChange = () => {
      onDataRef.current?.();
      queueFrame(tick);
    };
    onDataRef.current?.();
    drawRef.current();
    const unsubs: Array<() => void> = [];
    for (const s of sourcesRef.current) {
      if (s.key === undefined) continue;
      unsubs.push(liveStore.subscribe(s.channel, s.key as never, onChange));
    }
    return () => {
      cancelFrame(tick);
      for (const u of unsubs) u();
    };
  }, [sourcesKey]);

  return redraw;
}

/**
 * Runs `cb(value)` on mount and changes. No React render.
 * For imperative DOM writes. `value` is undefined without an entry.
 * `cb` needs no memoizing.
 *
 * The mount call precedes the first paint.
 * Later changes coalesce to one call per frame.
 * To see every value, use useLiveFrame with `onData`.
 */
export function useLiveEffect<C extends LiveChannel>(
  channel: C,
  key: LiveKey<C> | undefined,
  cb: (value: LiveValue<C> | undefined) => void
): void {
  const cbRef = useRef(cb);
  cbRef.current = cb;

  useLayoutEffect(() => {
    if (key === undefined) {
      cbRef.current(undefined);
      return;
    }
    cbRef.current(liveStore.get(channel, key));
    const tick = () => cbRef.current(liveStore.get(channel, key));
    const unsubscribe = liveStore.subscribe(channel, key, () => queueFrame(tick));
    return () => {
      cancelFrame(tick);
      unsubscribe();
    };
  }, [channel, key]);
}
