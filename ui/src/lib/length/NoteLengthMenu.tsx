/**
 * Popover for tempo-synced note lengths.
 * LengthField covers arbitrary precise lengths.
 *
 * Emits an index into the NOTE_DIVISION tables, not beats.
 * One click picks division and modifier together.
 */
import { useRef, useState } from "react";
import { AnchoredPopup } from "@/lib/AnchoredPopup";
import { NOTE_DIVISION_LABELS, NOTE_MOD_BUTTON_LABELS, NOTE_MOD_SUFFIXES, NOTE_MOD_TITLES } from "./lengthUnits";

export interface NoteLengthMenuProps {
  divisionIndex: number;
  onDivisionChange: (index: number) => void;
  // Pass both for division plus modifier, or neither.
  modIndex?: number;
  onModChange?: (index: number) => void;
  disabled?: boolean;
  className?: string;
}

export function NoteLengthMenu({
  divisionIndex,
  onDivisionChange,
  modIndex,
  onModChange,
  disabled,
  className,
}: NoteLengthMenuProps) {
  const [open, setOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const hasMod = modIndex !== undefined && onModChange !== undefined;

  const currentLabel = NOTE_DIVISION_LABELS[divisionIndex] ?? "—";
  const currentSuffix = modIndex !== undefined ? NOTE_MOD_SUFFIXES[modIndex] ?? "" : "";

  return (
    // Portaled so it can flip up instead of being cut.
    <div ref={rootRef} className={`nodrag nowheel note-length-menu ${className ?? ""}`}>
      <button
        type="button"
        disabled={disabled}
        onClick={() => setOpen((o) => !o)}
        className={`select__trigger note-length-menu__trigger ${
          disabled ? "select__trigger--disabled" : "select__trigger--enabled"
        } ${open ? "select__trigger--open" : "select__trigger--closed"}`}
      >
        <span className="note-length-menu__label">
          {currentLabel}
          {currentSuffix}
        </span>
        <svg width="8" height="8" viewBox="0 0 8 8" className={`select__chevron ${open ? "select__chevron--open" : ""}`}>
          <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      </button>
      {open && (
        <AnchoredPopup anchorRef={rootRef} onClose={() => setOpen(false)} className="note-length-menu__menu">
          {NOTE_DIVISION_LABELS.map((label, i) => (
            <div key={label} data-selected={i === divisionIndex} className={`note-length-menu__row ${i === divisionIndex ? "note-length-menu__row--selected" : ""}`}>
              <button
                type="button"
                onClick={() => {
                  onDivisionChange(i);
                  onModChange?.(0);
                  setOpen(false);
                }}
                className={`note-length-menu__division ${i === divisionIndex ? "note-length-menu__division--selected" : ""}`}
              >
                {label}
              </button>
              {hasMod &&
                onModChange &&
                NOTE_MOD_BUTTON_LABELS.map((modLabel, m) => (
                  <button
                    key={m}
                    type="button"
                    title={NOTE_MOD_TITLES[m]}
                    onClick={() => {
                      onDivisionChange(i);
                      onModChange(m);
                      setOpen(false);
                    }}
                    className={`note-length-menu__mod ${
                      i === divisionIndex && m === modIndex ? "note-length-menu__mod--selected" : ""
                    }`}
                  >
                    {modLabel}
                  </button>
                ))}
            </div>
          ))}
        </AnchoredPopup>
      )}
    </div>
  );
}
