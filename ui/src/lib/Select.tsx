/**
 * Plain dropdown for a few discrete choices.
 * Use SearchableSelect for long catalogues.
 */
import { createContext, useContext, useLayoutEffect, useRef, useState } from "react";
import { AnchoredPopup } from "./AnchoredPopup";

export interface SelectOption<T extends string | number = number> {
  value: T;
  label: string;
  // Shown on the closed trigger, for narrow cells.
  short?: string;
}

// On inside node param cells: selects get step arrows.
export const SelectStepperContext = createContext(false);

interface SelectProps<T extends string | number> {
  options: readonly SelectOption<T>[];
  value: T;
  onChange: (value: T) => void;
  disabled?: boolean;
  className?: string;
  title?: string;
  /** Shown when `value` matches nothing, as in mixed selections. */
  placeholder?: string;
  /** Prev and next arrows around the label. Defaults from SelectStepperContext. */
  stepper?: boolean;
}

// Cut text ends in one "." to keep more letters.
// Chromium ignores string values of text-overflow.
function FitLabel({ text }: { text: string }) {
  const ref = useRef<HTMLSpanElement>(null);
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const fit = () => {
      el.textContent = text;
      for (let n = text.length - 1; n > 0 && el.scrollWidth > el.clientWidth; n--) {
        el.textContent = `${text.slice(0, n).trimEnd()}.`;
      }
    };
    fit();
    const observer = new ResizeObserver(fit);
    observer.observe(el);
    void document.fonts.ready.then(fit);
    return () => observer.disconnect();
  }, [text]);
  // React renders no children; fit() owns the text.
  return <span ref={ref} className="select__label" />;
}

function StepArrow({ dir }: { dir: -1 | 1 }) {
  return (
    <svg width="8" height="8" viewBox="0 0 8 8" className="select__step-icon">
      <path
        d={dir < 0 ? "M5 1.5 L2.5 4 L5 6.5" : "M3 1.5 L5.5 4 L3 6.5"}
        fill="none"
        stroke="currentColor"
        strokeWidth="1.2"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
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
  stepper,
}: SelectProps<T>) {
  const [open, setOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const inCell = useContext(SelectStepperContext);
  const stepped = stepper ?? inCell;
  const index = options.findIndex((o) => o.value === value);
  const selected = index >= 0 ? options[index] : undefined;
  const label = selected?.short ?? selected?.label ?? placeholder;

  const step = (dir: -1 | 1) => {
    const next = index < 0 ? (dir > 0 ? 0 : options.length - 1) : index + dir;
    if (next >= 0 && next < options.length) onChange(options[next].value);
  };

  const trigger = (
    <button
      type="button"
      disabled={disabled}
      title={title ?? (stepped ? selected?.label : undefined)}
      onClick={() => setOpen((o) => !o)}
      className={`select__trigger ${
        disabled ? "select__trigger--disabled" : "select__trigger--enabled"
      } ${open ? "select__trigger--open" : "select__trigger--closed"}`}
    >
      {stepped ? <FitLabel text={label} /> : <span className="select__label">{label}</span>}
      {!stepped && (
        <svg width="8" height="8" viewBox="0 0 8 8" className={`select__chevron ${open ? "select__chevron--open" : ""}`}>
          <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      )}
    </button>
  );

  return (
    // The portaled list escapes node bounds and the live overlay.
    <div
      ref={rootRef}
      className={`nodrag nowheel select ${
        stepped ? `select--stepper ${open ? "select--open" : ""} ${disabled ? "select--disabled" : ""}` : ""
      } ${className}`}
    >
      {stepped ? (
        <>
          <button
            type="button"
            className="select__step"
            aria-label="Previous"
            tabIndex={-1}
            disabled={disabled || index === 0}
            onClick={() => step(-1)}
          >
            <StepArrow dir={-1} />
          </button>
          {trigger}
          <button
            type="button"
            className="select__step"
            aria-label="Next"
            tabIndex={-1}
            disabled={disabled || index === options.length - 1}
            onClick={() => step(1)}
          >
            <StepArrow dir={1} />
          </button>
        </>
      ) : (
        trigger
      )}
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
