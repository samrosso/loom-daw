/**
 * React bindings for liveStore. Both hooks accept an `undefined` key, which
 * means "nothing to watch": they subscribe to nothing and cost nothing.
 */
import { useCallback, useLayoutEffect, useRef, useSyncExternalStore } from "react";
import { liveStore, type LiveChannel, type LiveKey, type LiveValue } from "@/live/liveStore";
import { BEAT_DOM, cancelBeat, requestBeat } from "@/live/frameBeat";

const NOOP_UNSUBSCRIBE = () => {};

// Live visuals share one animation-frame request with the overlay, the wires
// and the Signal Field (frameBeat.ts), instead of one per component. Callbacks
// queued during a frame's lifetime run together on the next frame, in the order
// they were first queued; queueing the same function twice before the frame
// runs collapses to one call.
function queueFrame(cb: () => void): void {
  requestBeat(BEAT_DOM, cb);
}

function cancelFrame(cb: () => void): void {
  cancelBeat(BEAT_DOM, cb);
}

/**
 * The live value of one key, re-rendering the caller only when that key's own
 * value changes. `fallback` is returned while the channel has no entry for the
 * key. It is applied outside the store read, so an object literal fallback
 * does not break snapshot stability.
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
 * Like useLiveValue, but re-renders only when `select(value)` changes under
 * `isEqual`. For a slice that mixes rarely-changing fields (armed, recording)
 * with per-tick ones (elapsed time, level): the component watches just the
 * rare part here and reads the per-tick part through useLiveEffect or
 * useLiveFrame, so a tick re-renders nothing.
 *
 * `select` and `isEqual` are held in refs, so callers need not memoize them.
 * An equal result keeps the previous reference, which is what keeps the
 * snapshot stable for useSyncExternalStore. `select` must return a primitive
 * or a fresh small object, never mutate its input.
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
  // `select` is part of the cache key: a selector that closes over props
  // (a row's path, a node's steps) must re-run when those props change, even
  // while the live value itself stays put (transport stopped, say).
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
 * Runs `draw()` at most once per animation frame after any of `sources`
 * changes, with no React render. For visuals fed by several keys (a meter's
 * peak, RMS and true-peak, say) or that must not write the DOM once per tick:
 * a burst of ticks costs one write. `draw` reads the latest values itself
 * through liveStore.get and keeps any ballistics/hold state in a ref or
 * closure, never in React state.
 *
 * `draw` also runs once synchronously on mount, in a layout effect, so the
 * first paint already shows real values. It is held in a ref, so callers need
 * not memoize it. The returned function runs `draw` immediately (call it from
 * a layout effect when a prop that `draw` depends on changes).
 *
 * `onData`, when given, runs synchronously on every change (and on mount),
 * before the frame is scheduled. Use it for state that must see every tick
 * even when frames are dropped, such as a history trail or a scrolling
 * canvas column; keep it to cheap bookkeeping and leave DOM writes to `draw`.
 */
export function useLiveFrame(sources: readonly LiveSource[], draw: () => void, onData?: () => void): () => void {
  const drawRef = useRef(draw);
  drawRef.current = draw;
  const onDataRef = useRef(onData);
  onDataRef.current = onData;
  const redraw = useCallback(() => drawRef.current(), []);

  // The array is usually rebuilt every render; its content is what matters.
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
 * Runs `cb(value)` on mount and then after changes of the key's value, with
 * no React render. For imperative DOM writes through refs. `value` is
 * undefined while the channel has no entry for the key. `cb` is held in a ref,
 * so callers need not memoize it, and it always sees the latest props.
 *
 * The mount call is synchronous, in a layout effect, so the first write lands
 * before the browser paints the freshly mounted element. After that, changes
 * are coalesced to one call per animation frame, with the value as of that
 * frame, so a burst of ticks (a page that fell behind) costs one DOM write.
 * Callers that must see every value, rather than the latest, belong on
 * useLiveFrame with an `onData` callback instead.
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
