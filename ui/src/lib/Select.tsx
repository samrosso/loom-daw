/**
 * A small, dependency-free dropdown — the same "custom control, no extra
 * package" approach as lib/knob/Knob.tsx and lib/Checkbox.tsx. Deliberately
 * lighter than lib/SearchableSelect.tsx: that one exists for a long,
 * filterable catalogue (the plugin picker's "Map Parameter" list); this one
 * is for a stepped param's handful of discrete choices (e.g. Filter's Mode,
 * LFO's Waveform/Division — see ParamKnob in ui/src/nodes/DeviceNode.tsx for
 * where the choice between a select/checkbox/knob gets made), so a plain
 * click-to-open list with no search box is enough.
 */
import { useRef, useState } from "react";
import { AnchoredPopup } from "./AnchoredPopup";

export interface SelectOption<T extends string | number = number> {
  value: T;
  label: string;
  // Shown on the closed trigger instead of `label` when set, for a narrow
  // grid cell ("12 dB" for "12 dB/oct"). The open list keeps `label`.
  short?: string;
}

interface SelectProps<T extends string | number> {
  options: readonly SelectOption<T>[];
  value: T;
  onChange: (value: T) => void;
  disabled?: boolean;
  className?: string;
  title?: string;
  /** Shown when no option matches `value` (a mixed multi-selection). */
  placeholder?: string;
}

// Every dropdown in the app is this one, in a node, a panel or a dialog:
// never a native <select>, which WebView2 draws with the OS's own popup.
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
    // The list is portaled (AnchoredPopup), so it escapes node bounds and the live overlay.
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
