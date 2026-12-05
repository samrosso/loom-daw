/**
 * Removes overflow clips from node text that already fits.
 * Every clip costs relayerizing on each pan or zoom frame.
 * `data-fits` makes them visible via nodes.css.
 *
 * Rechecked on text, size and font changes, before paint.
 * Visible flex boxes would grow to their text.
 * So `auto` minimum sizes are pinned to 0.
 * Inline boxes are skipped: their baseline would move.
 */

import { useEffect, type RefObject } from "react";

const ATTR = "data-fits";

/** For a graph canvas container's lifetime. */
export function useFitClip(ref: RefObject<HTMLElement | null>): void {
  useEffect(() => {
    const el = ref.current;
    return el === null ? undefined : installFitClip(el);
  }, [ref]);
}

function isCandidate(el: Element): el is HTMLElement {
  if (!(el instanceof HTMLElement)) return false;
  const cs = getComputedStyle(el);
  if (cs.textOverflow !== "ellipsis") return false;
  if (cs.overflowX !== "hidden" && cs.overflowX !== "clip") return false;
  return !cs.display.startsWith("inline");
}

/** "w"/"h" pin an automatic min size to 0. */
function minTokens(el: HTMLElement): string {
  const cs = getComputedStyle(el);
  const t: string[] = [];
  if (cs.minWidth === "auto") t.push("w");
  if (cs.minHeight === "auto") t.push("h");
  return t.join(" ");
}

export function installFitClip(root: HTMLElement): () => void {
  const tracked = new Map<HTMLElement, string>();
  const ro = new ResizeObserver((entries) => update(entries.map((e) => e.target as HTMLElement)));

  // Reads then writes: one layout per batch.
  function update(els: Iterable<HTMLElement>): void {
    const verdicts: [HTMLElement, boolean][] = [];
    for (const el of els) {
      if (!tracked.has(el)) continue;
      verdicts.push([el, el.scrollWidth <= el.clientWidth && el.scrollHeight <= el.clientHeight]);
    }
    for (const [el, fits] of verdicts) {
      if (fits) {
        const tokens = tracked.get(el) ?? "";
        if (el.getAttribute(ATTR) !== tokens) el.setAttribute(ATTR, tokens);
      } else if (el.hasAttribute(ATTR)) {
        el.removeAttribute(ATTR);
      }
    }
  }

  function track(subtree: Element): HTMLElement[] {
    const found: HTMLElement[] = [];
    const visit = (el: Element) => {
      if (!tracked.has(el as HTMLElement) && isCandidate(el)) {
        tracked.set(el, minTokens(el));
        ro.observe(el);
        found.push(el);
      }
    };
    if (subtree.closest(".react-flow__node") !== null) {
      visit(subtree);
      for (const el of subtree.querySelectorAll("*")) visit(el);
    } else {
      for (const el of subtree.querySelectorAll(".react-flow__node *")) visit(el);
    }
    return found;
  }

  function sweep(): void {
    for (const el of tracked.keys()) {
      if (!el.isConnected) {
        tracked.delete(el);
        ro.unobserve(el);
      }
    }
  }

  /** Tracked element a change landed in. */
  function owner(node: Node): HTMLElement | null {
    for (let n: Node | null = node; n !== null && n !== root; n = n.parentNode) {
      if (tracked.has(n as HTMLElement)) return n as HTMLElement;
    }
    return null;
  }

  const mo = new MutationObserver((records) => {
    const dirty = new Set<HTMLElement>();
    let removed = false;
    for (const r of records) {
      if (r.removedNodes.length > 0) removed = true;
      for (const n of r.addedNodes) if (n instanceof Element) for (const el of track(n)) dirty.add(el);
      const o = owner(r.target);
      if (o !== null) dirty.add(o);
    }
    if (removed) sweep();
    update(dirty);
  });
  mo.observe(root, { subtree: true, childList: true, characterData: true });
  update(track(root));

  const onFonts = () => update(tracked.keys());
  document.fonts.addEventListener("loadingdone", onFonts);

  return () => {
    mo.disconnect();
    ro.disconnect();
    document.fonts.removeEventListener("loadingdone", onFonts);
    for (const el of tracked.keys()) el.removeAttribute(ATTR);
    tracked.clear();
  };
}
