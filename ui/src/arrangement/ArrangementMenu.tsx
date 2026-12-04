/**
 * The Arrangement panel's one popup menu: the segment value menu, the
 * section right-click menu and the lane label menu all use it. Portaled to
 * document.body at fixed client coordinates, closed by an outside pointer
 * press or Escape. A submenu opens to the right on hover.
 */
import { useEffect, useLayoutEffect, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { ColorSwatchGrid } from "@/lib/ColorSwatchGrid";

// A Color submenu: the node menu's palette grid plus a custom pick.
export interface ArrangementColorPicker {
  current: string | null;             // the color the targets share, null when they disagree
  onPick: (hex: string) => void;      // commits, one undo step
  onPreview?: (hex: string) => void;  // live while the custom picker is dragged
}

export interface ArrangementMenuItem {
  label: string;
  onSelect?: () => void;
  disabled?: boolean;
  danger?: boolean;
  // Greyed secondary text after the label ("not connected").
  detail?: string;
  detailMuted?: boolean;
  checked?: boolean;
  children?: ArrangementMenuItem[];
  // Lays `children` out in columns: for a long flat list with no submenus.
  childGrid?: boolean;
  // Opens the shared color grid as this item's submenu instead of `children`.
  colorPicker?: ArrangementColorPicker;
  separatorBefore?: boolean;
}

interface Props {
  x: number;
  y: number;
  items: ArrangementMenuItem[];
  onClose: () => void;
}

// The swatch grid, then "Custom..." behind a hidden native color input.
// Its input event only previews; the native change event, fired once when
// the OS picker closes, commits, so a drag through the picker is one undo
// step. A preview still pending when the menu goes away is committed then.
function ColorPanel({ picker, onClose }: { picker: ArrangementColorPicker; onClose: () => void }) {
  const inputRef = useRef<HTMLInputElement>(null);
  const pending = useRef<string | null>(null);
  const latest = useRef({ picker, onClose });
  latest.current = { picker, onClose };

  useEffect(() => {
    const input = inputRef.current;
    if (!input) return;
    const onChange = () => {
      pending.current = null;
      latest.current.picker.onPick(input.value);
      latest.current.onClose();
    };
    input.addEventListener("change", onChange);
    return () => {
      input.removeEventListener("change", onChange);
      if (pending.current) latest.current.picker.onPick(pending.current);
    };
  }, []);

  return (
    <>
      <ColorSwatchGrid
        current={picker.current}
        onPick={(hex) => {
          picker.onPick(hex);
          onClose();
        }}
      />
      <div className="arrangement-menu__separator" />
      <button type="button" className="arrangement-menu__item popup-surface__item" onClick={() => inputRef.current?.click()}>
        <span className="arrangement-menu__check" />
        <span className="arrangement-menu__label">Custom…</span>
      </button>
      <input
        ref={inputRef}
        type="color"
        className="context-menu__color-custom-input"
        defaultValue={picker.current ?? "#3b82f6"}
        onInput={(e) => {
          pending.current = e.currentTarget.value;
          picker.onPreview?.(e.currentTarget.value);
        }}
        aria-label="Custom color"
      />
    </>
  );
}

// A submenu beside its row, lifted when it would run past the window's
// bottom edge, so a long list opened low in the panel stays reachable.
function SubMenu({ grid, children }: { grid?: boolean; children: React.ReactNode }) {
  const ref = useRef<HTMLDivElement>(null);
  const [lift, setLift] = useState(0);

  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const r = el.getBoundingClientRect();
    const over = r.bottom - (window.innerHeight - 4);
    if (over > 0) setLift(Math.min(over, r.top - 4));
  }, []);

  return (
    <div
      ref={ref}
      className={`arrangement-menu arrangement-menu--sub popup-surface popup-menu ${grid ? "arrangement-menu--grid" : ""}`}
      style={lift > 0 ? { transform: `translateY(${-lift}px)` } : undefined}
    >
      {children}
    </div>
  );
}

function MenuList({ items, onClose }: { items: ArrangementMenuItem[]; onClose: () => void }) {
  const [openSub, setOpenSub] = useState<number | null>(null);

  return (
    <>
      {items.map((item, i) => (
        <div key={`${item.label}-${i}`} className="arrangement-menu__row" onPointerEnter={() => setOpenSub(item.children || item.colorPicker ? i : null)}>
          {item.separatorBefore && <div className="arrangement-menu__separator" />}
          <button
            type="button"
            disabled={item.disabled}
            className={`arrangement-menu__item popup-surface__item ${item.danger ? "arrangement-menu__item--danger" : ""} ${
              item.disabled ? "arrangement-menu__item--disabled popup-surface__item--disabled" : ""
            }`}
            onClick={() => {
              if (item.disabled || item.children || item.colorPicker) return;
              item.onSelect?.();
              onClose();
            }}
          >
            <span className="arrangement-menu__check">{item.checked ? "✓" : ""}</span>
            <span className="arrangement-menu__label">{item.label}</span>
            {item.detail && (
              <span className={`arrangement-menu__detail ${item.detailMuted ? "arrangement-menu__detail--muted" : ""}`}>
                {item.detail}
              </span>
            )}
            {(item.children || item.colorPicker) && <span className="arrangement-menu__chevron">›</span>}
          </button>
          {item.children && openSub === i && (
            <SubMenu grid={item.childGrid}>
              <MenuList items={item.children} onClose={onClose} />
            </SubMenu>
          )}
          {item.colorPicker && openSub === i && (
            <SubMenu>
              <ColorPanel picker={item.colorPicker} onClose={onClose} />
            </SubMenu>
          )}
        </div>
      ))}
    </>
  );
}

export function ArrangementMenu({ x, y, items, onClose }: Props) {
  const ref = useRef<HTMLDivElement>(null);
  const [pos, setPos] = useState({ x, y });

  // Keep the menu on screen: measured after mount, nudged in from the
  // window's right and bottom edges.
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const r = el.getBoundingClientRect();
    setPos({
      x: Math.max(4, Math.min(x, window.innerWidth - r.width - 4)),
      y: Math.max(4, Math.min(y, window.innerHeight - r.height - 4)),
    });
  }, [x, y]);

  useEffect(() => {
    function onPointerDown(e: PointerEvent) {
      if (ref.current && !ref.current.contains(e.target as Node)) onClose();
    }
    function onKey(e: KeyboardEvent) {
      if (e.key === "Escape") onClose();
    }
    window.addEventListener("pointerdown", onPointerDown, true);
    window.addEventListener("keydown", onKey);
    return () => {
      window.removeEventListener("pointerdown", onPointerDown, true);
      window.removeEventListener("keydown", onKey);
    };
  }, [onClose]);

  return createPortal(
    <div
      ref={ref}
      className="arrangement-menu popup-surface popup-menu"
      style={{ left: pos.x, top: pos.y }}
      onContextMenu={(e) => e.preventDefault()}
    >
      <MenuList items={items} onClose={onClose} />
    </div>,
    document.body
  );
}
