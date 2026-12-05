/**
 * Plain dropdown for a few discrete choices.
 * Use SearchableSelect for long catalogues.
 */
import { useRef, useState } from "react";
import { AnchoredPopup } from "./AnchoredPopup";

export interface SelectOption<T extends string | number = number> {
  value: T;
  label: string;
  // Shown on the closed trigger, for narrow cells.
  short?: string;
}

interface SelectProps<T extends string | number> {
  options: readonly SelectOption<T>[];
  value: T;
  onChange: (value: T) => void;
  disabled?: boolean;
  className?: string;
  title?: string;
  /** Shown when `value` matches nothing, as in mixed selections. */
  placeholder?: string;
}

// Never use a native <select>: WebView2 draws OS popups.
export function Select<T extends string | number = number>({
  options,
  value,
  onChange,
  disabled,
  className = "",
  title,
  placeholder = "—",
}: SelectProps<T>) {
  const [open, setOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const selected = options.find((o) => o.value === value);

  return (
    // The portaled list escapes node bounds and the live overlay.
    <div ref={rootRef} className={`nodrag nowheel select ${className}`}>
      <button
        type="button"
        disabled={disabled}
        title={title}
        onClick={() => setOpen((o) => !o)}
        className={`select__trigger ${
          disabled ? "select__trigger--disabled" : "select__trigger--enabled"
        } ${open ? "select__trigger--open" : "select__trigger--closed"}`}
      >
        <span className="select__label">{selected?.short ?? selected?.label ?? placeholder}</span>
        <svg width="8" height="8" viewBox="0 0 8 8" className={`select__chevron ${open ? "select__chevron--open" : ""}`}>
          <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      </button>
      {open && (
        <AnchoredPopup anchorRef={rootRef} onClose={() => setOpen(false)} className="select__menu">
          {options.map((o) => (
            <button
              key={o.value}
              type="button"
              data-selected={o.value === value}
              className={`select__option ${o.value === value ? "select__option--selected" : ""}`}
              onClick={() => {
                onChange(o.value);
                setOpen(false);
              }}
            >
              {o.label}
            </button>
          ))}
        </AnchoredPopup>
      )}
    </div>
  );
}
