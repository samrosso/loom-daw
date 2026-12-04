/**
 * Pan and zoom on the compositor thread.
 *
 * React Flow moves the graph by rewriting `.react-flow__viewport`'s inline
 * transform. Any main-thread transform change, even a pure translate on a
 * will-change layer, makes Chromium re-layerize the whole page: about 15 to
 * 20 ms a frame on a 90-node project, so pans and zooms ran at 30 to 40 fps.
 * A Web Animation's transform is applied on the compositor, and replacing its
 * keyframes costs no layerization at all.
 *
 * So while a gesture runs, a fill-forwards animation holds the viewport's
 * transform, and every inline write React Flow makes is mirrored into its
 * keyframes (an animation overrides inline style, so the two always agree).
 * will-change: transform rides along: without it the compositor re-rasters
 * every tile of the animated layer on each sub-pixel move (about 2400 tiles
 * a second, measured), which saturates the GPU process instead.
 * About 150 ms after the gesture ends both are dropped, and the inline
 * transform takes over at the same value, so the graph re-rasterizes crisply
 * at the final zoom.
 *
 * The minimap would undo all of this: it re-renders on every camera move, and
 * its changing SVG geometry re-layerizes the page each frame (pan p95 36 ms
 * instead of 18 ms while playing). So for the gesture it is swapped for a
 * static copy of itself and catches up on release. Not when the gesture is
 * driven from the minimap itself (pointer over it), where it must follow.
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

// Hides the live minimap behind an inert copy of its current DOM.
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
