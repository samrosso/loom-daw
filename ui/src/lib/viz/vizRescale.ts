/**
 * Resizes every VizCanvas backing store. CSS zoom blurs a stale bitmap.
 * Canvas.tsx notifies after zoom settles. Monitor changes arrive as resize.
 */
const listeners = new Set<() => void>();
let timer: ReturnType<typeof setTimeout> | null = null;

export function subscribeVizRescale(fn: () => void): () => void {
  listeners.add(fn);
  return () => listeners.delete(fn);
}

/** Redraws all after `delayMs` quiet: once per zoom gesture. */
export function notifyVizRescale(delayMs = 120): void {
  if (timer !== null) clearTimeout(timer);
  timer = setTimeout(() => {
    timer = null;
    for (const fn of listeners) fn();
  }, delayMs);
}

if (typeof window !== "undefined") window.addEventListener("resize", () => notifyVizRescale());
