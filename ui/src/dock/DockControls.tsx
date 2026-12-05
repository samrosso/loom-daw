/**
 * Shared controls for the dock editors:
 *
 * - Toggle: a chip, green when on.
 * - Menu: DockMenu, which opens a DockPopover.
 * - Action: a plain chip with a verb.
 *
 * Popovers apply at once. Escape or outside click closes.
 * So does a DockMenuItem unless keepOpen.
 *
 * DockField commits on Enter or blur. Escape discards.
 */
import {
  createContext,
  useContext,
  useEffect,
  useRef,
  useState,
  type ReactNode,
  type RefObject,
} from "react";
import { AnchoredPopup } from "@/lib/AnchoredPopup";
import { chipButtonClass } from "@/lib/buttonStyles";

const CloseContext = createContext<() => void>(() => {});

/** Closes the popover this is rendered in. */
export function useDockMenuClose(): () => void {
  return useContext(CloseContext);
}

/** A menu chip that opens its children in a popover. */
export function DockMenu({
  label,
  value,
  hint,
  compact = false,
  disabled = false,
  className = "",
  popoverClassName = "",
  onOpenChange,
  children,
}: {
  label?: string;
  value: ReactNode;
  hint: string;
  onOpenChange?: (open: boolean) => void;
  // Narrow dock: the grey label drops, the value stays.
  compact?: boolean;
  disabled?: boolean;
  className?: string;
  popoverClassName?: string;
  children: ReactNode | (() => ReactNode);
}) {
  const [open, setOpen] = useState(false);
  const anchorRef = useRef<HTMLButtonElement>(null);
  const close = () => setOpen(false);
  const onOpenChangeRef = useRef(onOpenChange);
  onOpenChangeRef.current = onOpenChange;
  useEffect(() => onOpenChangeRef.current?.(open), [open]);
  return (
    <>
      <button
        ref={anchorRef}
        type="button"
        disabled={disabled}
        aria-haspopup="dialog"
        aria-expanded={open}
        onClick={() => setOpen((o) => !o)}
        className={chipButtonClass("neutral", `dock-menu${open ? " dock-menu--open" : ""} ${className}`)}
        data-hint={hint}
      >
        {label && !compact && <span className="dock-menu__label">{label}</span>}
        <span className="dock-menu__value">{value}</span>
      </button>
      {open && (
        <DockPopover anchorRef={anchorRef} onClose={close} className={popoverClassName}>
          <CloseContext.Provider value={close}>{typeof children === "function" ? children() : children}</CloseContext.Provider>
        </DockPopover>
      )}
    </>
  );
}

/** The popover surface under a menu chip. */
export function DockPopover({
  anchorRef,
  onClose,
  className = "",
  children,
}: {
  anchorRef: RefObject<HTMLElement | null>;
  onClose: () => void;
  className?: string;
  children: ReactNode;
}) {
  return (
    <AnchoredPopup anchorRef={anchorRef} onClose={onClose} className={`dock-popover ${className}`}>
      {children}
    </AnchoredPopup>
  );
}

/** A titled group inside a popover: Grid, Scale, Time, Pitch. */
export function DockPopSection({ title, children }: { title: ReactNode; children: ReactNode }) {
  return (
    <div className="dock-pop-section">
      <div className="dock-pop-section__title">{title}</div>
      {children}
    </div>
  );
}

/** A row of label + control inside a popover section. */
export function DockPopRow({ children }: { children: ReactNode }) {
  return <div className="dock-pop-row">{children}</div>;
}

/** A menu command with its shortcut. */
export function DockMenuItem({
  label,
  shortcut,
  hint,
  disabled = false,
  keepOpen = false,
  onSelect,
}: {
  label: ReactNode;
  shortcut?: string;
  hint?: string;
  disabled?: boolean;
  keepOpen?: boolean;
  onSelect: () => void;
}) {
  const close = useContext(CloseContext);
  return (
    <button
      type="button"
      disabled={disabled}
      className="dock-menu-item"
      data-hint={hint}
      onClick={() => {
        onSelect();
        if (!keepOpen) close();
      }}
    >
      <span>{label}</span>
      {shortcut && <kbd className="dock-menu-item__key">{shortcut}</kbd>}
    </button>
  );
}

/** An action chip inside a popover. keepOpen leaves the popover up. */
export function DockPopAction({
  children,
  hint,
  disabled = false,
  keepOpen = false,
  onClick,
}: {
  children: ReactNode;
  hint?: string;
  disabled?: boolean;
  keepOpen?: boolean;
  onClick: () => void;
}) {
  const close = useContext(CloseContext);
  return (
    <button
      type="button"
      disabled={disabled}
      className={chipButtonClass("neutral")}
      data-hint={hint}
      onClick={() => {
        onClick();
        if (!keepOpen) close();
      }}
    >
      {children}
    </button>
  );
}

/** Joined chips for one choice among several. Wraps onto a second row when long. */
export function DockSegmented<T extends string | number>({
  options,
  value,
  onChange,
  hint,
}: {
  options: { value: T; label: string; hint?: string }[];
  value: T;
  onChange: (value: T) => void;
  hint?: string;
}) {
  return (
    <div className="dock-segment dock-segment--wrap" role="radiogroup" data-hint={hint}>
      {options.map((o) => (
        <button
          key={String(o.value)}
          type="button"
          role="radio"
          aria-checked={o.value === value}
          onClick={() => onChange(o.value)}
          className={chipButtonClass(o.value === value ? "selected" : "neutral")}
          data-hint={o.hint}
        >
          {o.label}
        </button>
      ))}
    </div>
  );
}

/** Scrolling single-choice list, when chips would not fit. */
export function DockChoiceList<T extends string | number>({
  options,
  value,
  onChange,
}: {
  options: { value: T; label: string }[];
  value: T;
  onChange: (value: T) => void;
}) {
  const listRef = useRef<HTMLDivElement>(null);
  useEffect(() => {
    listRef.current?.querySelector<HTMLElement>("[aria-checked='true']")?.scrollIntoView({ block: "nearest" });
  }, []);
  return (
    <div ref={listRef} className="dock-choice-list" role="radiogroup">
      {options.map((o) => (
        <button
          key={String(o.value)}
          type="button"
          role="radio"
          aria-checked={o.value === value}
          onClick={() => onChange(o.value)}
          className={`dock-choice-list__item${o.value === value ? " dock-choice-list__item--on" : ""}`}
        >
          {o.label}
        </button>
      ))}
    </div>
  );
}

/** 6x2 pitch class grid for a scale root. */
export function DockRootGrid({ names, value, onChange }: { names: string[]; value: number; onChange: (root: number) => void }) {
  return (
    <div className="dock-root-grid" role="radiogroup">
      {names.map((name, i) => (
        <button
          key={name}
          type="button"
          role="radio"
          aria-checked={i === value}
          onClick={() => onChange(i)}
          className={`dock-root-grid__key${i === value ? " dock-root-grid__key--on" : ""}`}
        >
          {name}
        </button>
      ))}
    </div>
  );
}

/**
 * Typing stays local until Enter or blur commits.
 * Keys never reach the editor's shortcuts while focused.
 */
export function DockField({
  label,
  value,
  width,
  hint,
  suffix,
  onCommit,
}: {
  label?: string;
  value: string;
  width: string;
  hint?: string;
  suffix?: string;
  onCommit: (text: string) => void;
}) {
  const [text, setText] = useState<string | null>(null);
  const discard = useRef(false);
  const done = () => {
    const t = text;
    setText(null);
    if (discard.current) {
      discard.current = false;
      return;
    }
    if (t !== null && t.trim() !== "" && t !== value) onCommit(t);
  };
  return (
    <label className="dock-field" data-hint={hint}>
      {label && <span className="dock-field-label">{label}</span>}
      <input
        type="text"
        spellCheck={false}
        className="field-input dock-field__input nowheel"
        style={{ width }}
        value={text ?? value}
        onFocus={(e) => e.currentTarget.select()}
        onChange={(e) => setText(e.target.value)}
        onBlur={done}
        onKeyDown={(e) => {
          if (e.key === "Enter") e.currentTarget.blur();
          else if (e.key === "Escape") {
            discard.current = true;
            e.currentTarget.blur();
          }
          e.stopPropagation();
        }}
      />
      {suffix && <span className="dock-field__suffix">{suffix}</span>}
    </label>
  );
}

/**
 * What the sub-bar's actions act on.
 * Green with a clear cross when something is selected.
 */
export function DockScope({ text, selected, hint, onClear }: { text: string; selected: boolean; hint: string; onClear: () => void }) {
  return (
    <>
      <span className={`dock-scope${selected ? " dock-scope--selected" : ""}`} data-hint={hint}>
        {text}
      </span>
      {selected && (
        <button type="button" className={chipButtonClass("neutral", "dock-clear")} onClick={onClear} aria-label="Clear the selection" data-hint="Clear the selection   [Esc]">
          <svg viewBox="0 0 10 10" aria-hidden>
            <path d="M2 2l6 6M8 2l-6 6" />
          </svg>
        </button>
      )}
    </>
  );
}

/** Width of an element, live. The dock editors fold their bars on it. */
export function useElementWidth(ref: RefObject<HTMLElement | null>): number {
  const [w, setW] = useState(0);
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    const ro = new ResizeObserver(() => setW(el.clientWidth));
    ro.observe(el);
    setW(el.clientWidth);
    return () => ro.disconnect();
  }, [ref]);
  return w;
}

/** Below this width the menu chips drop their grey labels. */
export const DOCK_COMPACT_PX = 1100;
/** Below this width secondary tools fold into the ⋯ menu. */
export const DOCK_NARROW_PX = 800;
