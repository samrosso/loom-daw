/**
 * Searchable dropdown for long lists.
 * Typing filters by label. Arrows, Home, End and Enter work.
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
  autoFocus?: boolean;
  id?: string;
  onEscape?: () => void;
}

export function SearchableSelect<T extends string | number>({
  options,
  value,
  onChange,
  placeholder = "Search…",
  className = "",
  autoFocus = false,
  id,
  onEscape,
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

  // Clamped at render: options can shrink while open.
  const active = Math.max(0, Math.min(activeIndex, filtered.length - 1));

  const openList = () => {
    setQuery("");
    // Start on the current value.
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
    // The portaled list escapes node bounds and the live overlay.
    <div ref={rootRef} className={`nodrag nowheel searchable-select ${className}`}>
      <input
        id={id}
        type="text"
        value={open ? query : selectedLabel}
        placeholder={placeholder}
        role="combobox"
        aria-expanded={open}
        autoFocus={autoFocus}
        onFocus={openList}
        // Wheel or resize closes the list but keeps focus.
        onClick={() => !open && openList()}
        onChange={(e) => {
          setQuery(e.target.value);
          setActiveIndex(0);
          setOpen(true);
        }}
        onKeyDown={(e) => {
          if (e.key === "Escape") {
            setOpen(false);
            e.currentTarget.blur();
            onEscape?.();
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
      <svg
        width="8"
        height="8"
        viewBox="0 0 8 8"
        aria-hidden
        className={`select__chevron searchable-select__chevron${open ? " select__chevron--open" : ""}`}
      >
        <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
      </svg>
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
