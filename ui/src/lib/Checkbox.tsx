/**
 * A small, dependency-free checkbox primitive — same "custom control, no
 * extra package" precedent as lib/knob/Knob.tsx and lib/SearchableSelect.tsx.
 * For a stepped param whose range spans exactly one step (e.g. Sampler's
 * Loop/One-Shot, StereoUtility's Invert L/R, LFO's Sync) — a 0/1 toggle has
 * no business being a knob a user has to drag-and-guess at; see
 * ParamKnob (ui/src/nodes/DeviceNode.tsx) for the DAW-parameter-specific
 * wrapper that decides when to reach for this instead of the knob.
 */
export interface CheckboxProps {
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
  size?: number;
  color?: string;
}

export function Checkbox({ checked, onChange, disabled, size = 13, color }: CheckboxProps) {
  return (
    <button
      type="button"
      role="checkbox"
      aria-checked={checked}
      disabled={disabled}
      onClick={() => onChange(!checked)}
      className={`nodrag checkbox ${
        disabled ? "checkbox--disabled" : checked ? "checkbox--checked" : "checkbox--unchecked"
      }`}
      style={{ width: size, height: size, ...(color === undefined ? null : { "--checkbox-color": color }) } as React.CSSProperties}
    >
      {checked && (
        <svg viewBox="0 0 12 12" width={size - 5} height={size - 5} className="checkbox__icon">
          <path
            d="M2 6.2 L4.8 9 L10 3"
            fill="none"
            className="checkbox__tick"
            strokeWidth={1.6}
            strokeLinecap="round"
            strokeLinejoin="round"
          />
        </svg>
      )}
    </button>
  );
}
