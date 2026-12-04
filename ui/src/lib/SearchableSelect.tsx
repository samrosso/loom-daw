/**
 * A small, dependency-free searchable dropdown — the same "custom control,
 * no extra package" approach as lib/knob/Knob.tsx, for the one place this
 * app used a raw <select> (PluginDeviceNode.tsx's "Map Parameter" dropdown)
 * and any future one. The list is portaled through lib/AnchoredPopup.tsx so
 * no node or panel clip can cut it off.
 *
 * Typing filters the option list by label (case-insensitive substring) and
 * moves the keyboard highlight to the top match. ArrowUp/ArrowDown move the
 * highlight (ArrowDown also reopens a list closed while focused), Home/End
 * jump to either end, Enter picks the highlighted option. Clicking an option
 * picks it too. Closes on Escape, blur, or a click outside.
 */
import { useEffect, useMemo, useRef, useState } from "react";
import { AnchoredPopup } from "./AnchoredPopup";

export interface SearchableSelectOption<T extends string | number> {
  value: T;
  label: string;
}

interface SearchableSelectProps<T extends string | number> {
  options: SearchableSelectOption<T>[];
  value: T | "";
  onChange: (value: T) => void;
  placeholder?: string;
  className?: string;
}

export function SearchableSelect<T extends string | number>({
  options,
  value,
  onChange,
  placeholder = "Search…",
  className = "",
}: SearchableSelectProps<T>) {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const [activeIndex, setActiveIndex] = useState(0);
  const rootRef = useRef<HTMLDivElement>(null);
  const optionRefs = useRef<(HTMLButtonElement | null)[]>([]);

  const selectedLabel = options.find((o) => o.value === value)?.label ?? "";

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return q ? options.filter((o) => o.label.toLowerCase().includes(q)) : options;
  }, [options, query]);

  // Clamped at render: the options list can shrink while the menu is open.
  const active = Math.max(0, Math.min(activeIndex, filtered.length - 1));

  const openList = () => {
    setQuery("");
    // Start on the current value, so ArrowDown moves on from it.
    setActiveIndex(Math.max(0, options.findIndex((o) => o.value === value)));
    setOpen(true);
  };

  const pick = (option: SearchableSelectOption<T>) => {
    onChange(option.value);
    setOpen(false);
  };

  useEffect(() => {
    if (open) optionRefs.current[active]?.scrollIntoView({ block: "nearest" });
  }, [open, active]);

  return (
    // The list is portaled (AnchoredPopup), so it escapes node bounds and the live overlay.
    <div ref={rootRef} className={`nodrag nowheel searchable-select ${className}`}>
      <input
        type="text"
        value={open ? query : selectedLabel}
        placeholder={placeholder}
        role="combobox"
        aria-expanded={open}
        onFocus={openList}
        onChange={(e) => {
          setQuery(e.target.value);
          setActiveIndex(0);
          setOpen(true);
        }}
        onKeyDown={(e) => {
          if (e.key === "Escape") {
            setOpen(false);
            e.currentTarget.blur();
            return;
          }
          if (!open) {
            if (e.key === "ArrowDown") {
              e.preventDefault();
              openList();
            }
            return;
          }
          const last = filtered.length - 1;
          if (e.key === "ArrowDown") {
            e.preventDefault();
            setActiveIndex(Math.min(active + 1, last));
          } else if (e.key === "ArrowUp") {
            e.preventDefault();
            setActiveIndex(Math.max(active - 1, 0));
          } else if (e.key === "Home") {
            e.preventDefault();
            setActiveIndex(0);
          } else if (e.key === "End") {
            e.preventDefault();
            setActiveIndex(Math.max(last, 0));
          } else if (e.key === "Enter" && filtered.length > 0) {
            e.preventDefault();
            pick(filtered[active]);
            e.currentTarget.blur();
          }
        }}
        className="field-input searchable-select__input"
      />
      {open && (
        <AnchoredPopup anchorRef={rootRef} onClose={() => setOpen(false)} className="select__menu searchable-select__menu">
          {filtered.length === 0 && <div className="searchable-select__empty">No matches</div>}
          {filtered.map((o, i) => (
            <button
              key={String(o.value)}
              ref={(el) => {
                optionRefs.current[i] = el;
              }}
              type="button"
              tabIndex={-1}
              data-selected={o.value === value}
              className={[
                "select__option searchable-select__option",
                o.value === value ? "select__option--selected" : "",
                i === active ? "searchable-select__option--active" : "",
              ].join(" ")}
              onClick={() => pick(o)}
            >
              {o.label}
            </button>
          ))}
        </AnchoredPopup>
      )}
    </div>
  );
}
