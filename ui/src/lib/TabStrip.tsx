/**
 * Every tab strip: panels, dialogs and nodes.
 * Radix gives arrow keys, roving focus and aria.
 */
import type { KeyboardEvent, ReactNode } from "react";
import * as Tabs from "@radix-ui/react-tabs";

export type TabMark = "changed" | "driven" | undefined;

export interface TabItem<T extends string> {
  id: T;
  label: ReactNode;
  title?: string;
  // A dot for edited or modulated content.
  mark?: TabMark;
  // For --tab-accent overrides.
  className?: string;
  hint?: string;
  // Gives the tab a close cross.
  onClose?: () => void;
  closeLabel?: string;
}

const MARK_TITLE = { changed: "edited", driven: "modulated" } as const;

// Bubbling keys would move or select the React Flow node.
const NAV_KEYS = new Set(["ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Home", "End", "Enter", " "]);
const keepKeys = (e: KeyboardEvent) => NAV_KEYS.has(e.key) && e.stopPropagation();

export function TabStrip<T extends string>({
  tabs,
  value,
  onChange,
  size = "panel",
  label,
  className,
  rootClassName,
  trailing,
  children,
}: {
  tabs: readonly TabItem<T>[];
  value: T;
  onChange: (id: T) => void;
  size?: "panel" | "node";
  label?: string;
  className?: string;
  // Replaces tab-root, which renders no box.
  rootClassName?: string;
  // Non-tab content at the strip's end, such as a readout.
  trailing?: ReactNode;
  // Tabs.Content panels, when the strip owns them.
  children?: ReactNode;
}) {
  const node = size === "node";
  const tabClass = (t: TabItem<T>) =>
    `tab${node ? " tab--node nodrag" : ""}${t.onClose ? " tab--closable" : ""}${t.className ? ` ${t.className}` : ""}`;
  const titleOf = (t: TabItem<T>) => (t.mark && t.title ? `${t.title}: ${MARK_TITLE[t.mark]}` : t.title);
  const list = (
    <Tabs.List
      aria-label={label}
      className={`tab-strip${node ? " tab-strip--node" : ""}${className ? ` ${className}` : ""}`}
      onKeyDown={node ? keepKeys : undefined}
    >
      {tabs.map((t) => {
        const inner = (
          <>
            {t.label}
            {t.mark && <span className={`tab__mark tab__mark--${t.mark}`} />}
          </>
        );
        if (!t.onClose) {
          return (
            <Tabs.Trigger key={t.id} value={t.id} className={tabClass(t)} title={titleOf(t)} data-hint={t.hint}>
              {inner}
            </Tabs.Trigger>
          );
        }
        const close = t.onClose;
        // A button cannot hold the close button.
        return (
          <Tabs.Trigger key={t.id} value={t.id} asChild>
            <div className={tabClass(t)} title={titleOf(t)} data-hint={t.hint}>
              {inner}
              <button
                type="button"
                className="tab__close"
                aria-label={t.closeLabel ?? "Close"}
                onMouseDown={(e) => e.stopPropagation()}
                onClick={(e) => {
                  e.stopPropagation();
                  close();
                }}
              >
                <svg viewBox="0 0 10 10" aria-hidden>
                  <path d="M2 2l6 6M8 2l-6 6" />
                </svg>
              </button>
            </div>
          </Tabs.Trigger>
        );
      })}
      {trailing}
    </Tabs.List>
  );
  return (
    <Tabs.Root value={value} onValueChange={(v) => onChange(v as T)} className={rootClassName ?? "tab-root"}>
      {list}
      {children}
    </Tabs.Root>
  );
}
