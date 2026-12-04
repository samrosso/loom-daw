/**
 * NoteLengthMenu — a popover for picking a classic tempo-synced note length
 * (1/32 through 16/1, optionally with Straight/Dotted/Triplet), for any
 * Rate/Division-shaped param. The "fast, familiar list of musical values"
 * counterpart to LengthField's "arbitrary precise length" job — see that
 * file's own header comment for the split.
 *
 * Backed by the exact same NOTE_DIVISION_LABELS/NOTE_MOD_* tables every
 * backend ...beatsPerDivision table already matches (lengthUnits.ts) — the
 * value this emits is a stepped index into that table, not a beat count, so
 * it's a drop-in replacement for lib/Select.tsx wherever a param's steps are
 * that same division list (see DeviceNode.tsx's ParamKnob, which does this
 * automatically for any kind/name matching a plain Rate param).
 *
 * A row's own label selects that division at Straight; the N/./T buttons
 * next to it select that same division at a specific modifier — either way
 * one click commits a full division+modifier choice and closes, instead of
 * needing two separate controls the way Division and Mod currently are two
 * separate params/knobs (see DelayNode.tsx, the one caller combining both
 * modIndex/onModChange here into a single control).
 */
import { useRef, useState } from "react";
import { AnchoredPopup } from "@/lib/AnchoredPopup";
import { NOTE_DIVISION_LABELS, NOTE_MOD_BUTTON_LABELS, NOTE_MOD_SUFFIXES, NOTE_MOD_TITLES } from "./lengthUnits";

export interface NoteLengthMenuProps {
  divisionIndex: number;
  onDivisionChange: (index: number) => void;
  // Straight/Dotted/Triplet — omit both to render division-only rows (a
  // plain Rate param), pass both for a combined division+modifier picker
  // (Delay's Division+Mod pair).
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
    // The list is portaled (AnchoredPopup), like lib/Select.tsx's, so a
    // trigger at the bottom of a node flips it upward instead of cutting it.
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
