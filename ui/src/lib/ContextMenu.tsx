/**
 * Shared right-click menu chrome. Every context menu uses these.
 * Radix handles positioning and viewport flipping.
 */
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import type { ReactNode } from "react";

export const Root = RadixContextMenu.Root;
export const Trigger = RadixContextMenu.Trigger;
export const Sub = RadixContextMenu.Sub;

export function Content({
  children,
  onCloseAutoFocus,
}: {
  children: ReactNode;
  // A popover-opening menu item takes focus from the trigger.
  onCloseAutoFocus?: (event: Event) => void;
}) {
  return (
    <RadixContextMenu.Portal>
      <RadixContextMenu.Content
        collisionPadding={8}
        onCloseAutoFocus={onCloseAutoFocus}
        className="context-menu__content popup-surface popup-menu popup-surface--wide"
      >
        {children}
      </RadixContextMenu.Content>
    </RadixContextMenu.Portal>
  );
}

// Focus-return would blur an input the item just opened.
export const keepFocus = (event: Event) => event.preventDefault();

export function Item({
  children,
  icon,
  shortcut,
  onSelect,
  disabled,
  danger,
}: {
  children: ReactNode;
  icon?: ReactNode;
  shortcut?: string;
  onSelect?: () => void;
  disabled?: boolean;
  danger?: boolean;
}) {
  return (
    <RadixContextMenu.Item
      disabled={disabled}
      onSelect={onSelect}
      className={`context-menu__item popup-surface__item ${
        danger ? "context-menu__item--danger" : ""
      }`}
    >
      {icon}
      <span className="context-menu__text">{children}</span>
      {shortcut && <span className="context-menu__shortcut">{shortcut}</span>}
    </RadixContextMenu.Item>
  );
}

export function Separator() {
  return <RadixContextMenu.Separator className="context-menu__separator" />;
}

export function Label({ children }: { children: ReactNode }) {
  return <RadixContextMenu.Label className="context-menu__label">{children}</RadixContextMenu.Label>;
}

export function SubChevron() {
  return (
    <svg width="8" height="8" viewBox="0 0 8 8" aria-hidden className="context-menu__sub-chevron">
      <path d="M2.5 1 L5.5 4 L2.5 7" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

export function SubTrigger({ children, icon }: { children: ReactNode; icon?: ReactNode }) {
  return (
    <RadixContextMenu.SubTrigger className="context-menu__item context-menu__sub-trigger popup-surface__item">
      {icon}
      <span className="context-menu__text">{children}</span>
      <SubChevron />
    </RadixContextMenu.SubTrigger>
  );
}

// "always" lets tall submenus slide back on screen.
// Offsets are measured from the trigger row, not the menu.
// Borders overlap and first rows line up.
export const SUB_SIDE_OFFSET = 4;
export const SUB_ALIGN_OFFSET = -5;

export function SubContent({ children }: { children: ReactNode }) {
  return (
    <RadixContextMenu.Portal>
      <RadixContextMenu.SubContent
        sticky="always"
        collisionPadding={8}
        sideOffset={SUB_SIDE_OFFSET}
        alignOffset={SUB_ALIGN_OFFSET}
        className="context-menu__content context-menu__content--sub popup-surface popup-menu"
      >
        {children}
      </RadixContextMenu.SubContent>
    </RadixContextMenu.Portal>
  );
}
