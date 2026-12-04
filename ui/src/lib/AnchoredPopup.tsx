/**
 * A dropdown list anchored under a trigger, portaled to document.body at
 * fixed client coordinates so no node, panel or overflow clip can cut it
 * off (same approach as arrangement/ArrangementMenu.tsx). At least as wide
 * as the anchor, flipped above it when there is more room there, nudged in
 * from the window edges.
 *
 * Closes on a pointer press outside both the anchor and the popup, on
 * Escape, on a wheel outside the popup and on window resize: a canvas zoom
 * or pan would otherwise leave it floating away from its trigger.
 */
import { useEffect, useLayoutEffect, useRef, useState, type CSSProperties, type ReactNode, type RefObject } from "react";
import { createPortal } from "react-dom";

interface Props {
  anchorRef: RefObject<HTMLElement | null>;
  onClose: () => void;
  className?: string;
  children: ReactNode;
}

const GAP = 2;
const EDGE = 4;

export function AnchoredPopup({ anchorRef, onClose, className = "", children }: Props) {
  const ref = useRef<HTMLDivElement>(null);
  const [style, setStyle] = useState<CSSProperties>({ visibility: "hidden" });

  useLayoutEffect(() => {
    const anchor = anchorRef.current;
    const el = ref.current;
    if (!anchor || !el) return;
    const a = anchor.getBoundingClientRect();
    const minWidth = a.width;
    // Measure at the final min-width so the height and width are real.
    el.style.minWidth = `${minWidth}px`;
    const r = el.getBoundingClientRect();
    const below = window.innerHeight - a.bottom - GAP - EDGE;
    const above = a.top - GAP - EDGE;
    const flip = r.height > below && above > below;
    const maxHeight = Math.max(0, flip ? above : below);
    const left = Math.max(EDGE, Math.min(a.left, window.innerWidth - r.width - EDGE));
    // Flipped, pin the bottom edge so a list that shrinks (a search filter) stays against the anchor.
    const vertical = flip ? { bottom: window.innerHeight - a.top + GAP } : { top: a.bottom + GAP };
    setStyle({ left, ...vertical, minWidth, maxHeight: r.height > maxHeight ? maxHeight : undefined });
  }, [anchorRef]);

  // Scroll the selected option into view on open.
  useLayoutEffect(() => {
    if (style.visibility === "hidden") return;
    ref.current?.querySelector<HTMLElement>("[data-selected='true']")?.scrollIntoView({ block: "nearest" });
  }, [style]);

  const latestClose = useRef(onClose);
  latestClose.current = onClose;

  useEffect(() => {
    const inside = (t: EventTarget | null) =>
      t instanceof Node && (ref.current?.contains(t) || anchorRef.current?.contains(t));
    const onPointerDown = (e: PointerEvent) => {
      if (!inside(e.target)) latestClose.current();
    };
    const onWheel = (e: WheelEvent) => {
      if (!(e.target instanceof Node && ref.current?.contains(e.target))) latestClose.current();
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") latestClose.current();
    };
    const onResize = () => latestClose.current();
    window.addEventListener("pointerdown", onPointerDown, true);
    window.addEventListener("wheel", onWheel, { capture: true, passive: true });
    window.addEventListener("keydown", onKey);
    window.addEventListener("resize", onResize);
    return () => {
      window.removeEventListener("pointerdown", onPointerDown, true);
      window.removeEventListener("wheel", onWheel, true);
      window.removeEventListener("keydown", onKey);
      window.removeEventListener("resize", onResize);
    };
  }, [anchorRef]);

  return createPortal(
    <div ref={ref} className={`anchored-popup popup-surface ${className}`} style={style}>
      {children}
    </div>,
    document.body
  );
}
