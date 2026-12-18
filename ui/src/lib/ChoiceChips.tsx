/**
 * One choice among a few, as a row of chips.
 * Also one on/off chip. nodes/ParamChips binds both to params.
 */
import { chipButtonClass } from "@/lib/buttonStyles";

export interface ChipOption<T> {
  value: T;
  label: string;
  title?: string;
  hint?: string;
  disabled?: boolean;
}

// grid: equal columns. row: spaced, natural width, wraps.
// segment: joined. fill: joined, full width. wrap: joined, wraps.
export type ChipLook = "grid" | "row" | "segment" | "segment-fill" | "segment-wrap";

const LOOK_CLASS: Record<ChipLook, string> = {
  grid: "param-chips",
  row: "chip-row",
  segment: "chip-segment",
  "segment-fill": "chip-segment chip-segment--fill",
  "segment-wrap": "chip-segment chip-segment--wrap",
};

export function chipGroupClass(look: ChipLook, extra?: string): string {
  return extra ? `${LOOK_CLASS[look]} ${extra}` : LOOK_CLASS[look];
}

/** Buttons only. The caller owns the group element. */
export function ChipRadios<T extends string | number>({
  options,
  value,
  onChange,
  disabled,
}: {
  options: readonly ChipOption<T>[];
  value: T;
  onChange: (value: T) => void;
  disabled?: boolean;
}) {
  return options.map((o) => (
    <button
      key={String(o.value)}
      type="button"
      disabled={disabled || o.disabled}
      role="radio"
      aria-checked={o.value === value}
      title={o.title}
      data-hint={o.hint}
      onClick={() => o.value !== value && onChange(o.value)}
      className={chipButtonClass(o.value === value ? "selected" : "neutral")}
    >
      {o.label}
    </button>
  ));
}

// A disabled chip never shows as on.
export function ToggleChip({
  on,
  label,
  title,
  disabled,
  onClick,
}: {
  on: boolean;
  label: string;
  title?: string;
  disabled?: boolean;
  onClick: () => void;
}) {
  const shown = on && !disabled;
  return (
    <button
      type="button"
      aria-pressed={shown}
      title={title}
      disabled={disabled}
      onClick={onClick}
      className={chipButtonClass(shown ? "selected" : "neutral")}
    >
      {label}
    </button>
  );
}

export function ChoiceChips<T extends string | number>({
  options,
  value,
  onChange,
  look = "grid",
  className,
  label,
  hint,
  disabled,
}: {
  options: readonly ChipOption<T>[];
  value: T;
  onChange: (value: T) => void;
  look?: ChipLook;
  className?: string;
  label?: string;
  hint?: string;
  disabled?: boolean;
}) {
  return (
    <div className={chipGroupClass(look, className)} role="radiogroup" aria-label={label} data-hint={hint}>
      <ChipRadios options={options} value={value} onChange={onChange} disabled={disabled} />
    </div>
  );
}
