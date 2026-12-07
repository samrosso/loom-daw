/**
 * For stepped params spanning exactly one step.
 * ParamKnob in DeviceNode.tsx decides when to use it.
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
      className={`nodrag checkbox ${checked ? "checkbox--checked" : "checkbox--unchecked"}${
        disabled ? " checkbox--disabled" : ""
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
