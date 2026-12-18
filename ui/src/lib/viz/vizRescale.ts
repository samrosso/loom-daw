/**
 * Resizes every VizCanvas backing store. CSS zoom blurs a stale bitmap.
 * Canvas.tsx notifies after zoom settles. Monitor changes arrive as resize.
 */
type Listener = () => void | (() => void) | null;
const listeners = new Set<Listener>();
let timer: ReturnType<typeof setTimeout> | null = null;

/** A listener may return a commit closure. All reads run before any commit. */
export function subscribeVizRescale(fn: Listener): () => void {
  listeners.add(fn);
  return () => listeners.delete(fn);
}

/** Redraws all after `delayMs` quiet: once per zoom gesture. */
export function notifyVizRescale(delayMs = 120): void {
  if (timer !== null) clearTimeout(timer);
  timer = setTimeout(() => {
    timer = null;
    const commits: Array<() => void> = [];
    for (const fn of listeners) {
      const commit = fn();
      if (typeof commit === "function") commits.push(commit);
    }
    for (const commit of commits) commit();
  }, delayMs);
}

if (typeof window !== "undefined") window.addEventListener("resize", () => notifyVizRescale());
