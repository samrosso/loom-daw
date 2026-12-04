/**
 * Tells every VizCanvas to size its backing store again. The canvas zoom
 * scales a node with a CSS transform, so a bitmap sized for one zoom blurs at
 * another. Canvas.tsx calls `notifyVizRescale` once a zoom settles; a monitor
 * change (devicePixelRatio) arrives here as a window resize.
 */
const listeners = new Set<() => void>();
let timer: ReturnType<typeof setTimeout> | null = null;

export function subscribeVizRescale(fn: () => void): () => void {
  listeners.add(fn);
  return () => listeners.delete(fn);
}

/** Redraws every visualizer after `delayMs` of quiet, so a zoom gesture redraws once. */
export function notifyVizRescale(delayMs = 120): void {
  if (timer !== null) clearTimeout(timer);
  timer = setTimeout(() => {
    timer = null;
    for (const fn of listeners) fn();
  }, delayMs);
}

if (typeof window !== "undefined") window.addEventListener("resize", () => notifyVizRescale());
