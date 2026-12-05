/**
 * Pan and zoom on the compositor thread.
 * Main-thread transform changes re-layerize the whole page.
 * That costs 15 to 20 ms on 90 nodes.
 * Web Animation transforms run on the compositor instead.
 *
 * During gestures, a fill-forwards animation holds the transform.
 * React Flow's inline writes are mirrored into its keyframes.
 * will-change stops per-move tile rasters saturating the GPU.
 * Both drop 150 ms after, re-rastering crisply.
 * The minimap re-layerizes each frame: p95 36 vs 18 ms. Gestures swap in
 * a static copy. Not when driven from it.
 */
import { useCallback, useEffect, useRef, type RefObject } from "react";

interface Active {
  el: HTMLElement;
  anim: Animation;
  mo: MutationObserver;
  timer: number;
  frozen: { live: HTMLElement; copy: HTMLElement } | null;
}

const SETTLE_MS = 150;
const MINIMAP = ".react-flow__minimap";

// Swaps the live minimap for an inert DOM copy.
function freezeMinimap(container: HTMLElement): Active["frozen"] {
  const live = container.querySelector<HTMLElement>(MINIMAP);
  if (!live || live.matches(":hover")) return null;
  const copy = live.cloneNode(true) as HTMLElement;
  copy.removeAttribute("id");
  for (const n of copy.querySelectorAll("[id]")) n.removeAttribute("id");
  copy.setAttribute("aria-hidden", "true");
  copy.style.pointerEvents = "none";
  live.after(copy);
  live.style.display = "none";
  return { live, copy };
}

export function useCompositedViewport(
  containerRef: RefObject<HTMLElement | null>,
  enabled: () => boolean,
): { onMoveStart: () => void; onMoveEnd: () => void } {
  const active = useRef<Active | null>(null);

  const release = useCallback(() => {
    const a = active.current;
    if (a === null) return;
    window.clearTimeout(a.timer);
    a.mo.disconnect();
    a.anim.cancel();
    a.el.style.willChange = "";
    if (a.frozen) {
      a.frozen.live.style.display = "";
      a.frozen.copy.remove();
    }
    active.current = null;
  }, []);

  const onMoveStart = useCallback(() => {
    const a = active.current;
    if (a !== null) {
      window.clearTimeout(a.timer);
      return;
    }
    if (!enabled()) return;
    const container = containerRef.current;
    const el = container?.querySelector<HTMLElement>(".react-flow__viewport");
    if (!container || !el) return;
    const keyframes = (): Keyframe[] => {
      const transform = el.style.transform;
      return [{ transform }, { transform }];
    };
    el.style.willChange = "transform";
    const anim = el.animate(keyframes(), { duration: 1e9, fill: "forwards" });
    const mo = new MutationObserver(() => (anim.effect as KeyframeEffect | null)?.setKeyframes(keyframes()));
    mo.observe(el, { attributes: true, attributeFilter: ["style"] });
    active.current = { el, anim, mo, timer: 0, frozen: freezeMinimap(container) };
  }, [containerRef, enabled]);

  const onMoveEnd = useCallback(() => {
    const a = active.current;
    if (a === null) return;
    window.clearTimeout(a.timer);
    a.timer = window.setTimeout(release, SETTLE_MS);
  }, [release]);

  useEffect(() => release, [release]);

  return { onMoveStart, onMoveEnd };
}
