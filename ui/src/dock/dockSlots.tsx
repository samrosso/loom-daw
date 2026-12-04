/**
 * The dock header's two slots. BottomDock.tsx owns the header row; the tab
 * showing in the body fills the slots through portals, so every panel's
 * readouts and tools land in the same place with the same look, while the
 * state behind them (Follow, Paint, the selected clips...) stays in the
 * panel component that owns it.
 */
import { createContext, useContext, type ReactNode } from "react";
import { createPortal } from "react-dom";

export interface DockSlots {
  // Mono readouts right after the tabs: position, length, counts.
  meta: HTMLElement | null;
  // The tab's own settings, right-aligned before the dock's fixed icons.
  tools: HTMLElement | null;
}

export const DockSlotsContext = createContext<DockSlots>({ meta: null, tools: null });

/** Renders `meta` and `tools` into the dock header. Renders nothing outside a dock. */
export function DockHeader({ meta, tools }: { meta?: ReactNode; tools?: ReactNode }) {
  const slots = useContext(DockSlotsContext);
  return (
    <>
      {slots.meta && meta ? createPortal(meta, slots.meta) : null}
      {slots.tools && tools ? createPortal(tools, slots.tools) : null}
    </>
  );
}

/** A label before a header or sub-bar control: "Grid", "Snap". */
export function DockFieldLabel({ children }: { children: ReactNode }) {
  return <span className="dock-field-label">{children}</span>;
}

/** A thin vertical rule between groups of tools. */
export function DockSeparator() {
  return <span aria-hidden className="dock-separator" />;
}
