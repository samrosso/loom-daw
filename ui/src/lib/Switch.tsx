/**
 * The on/off switch for preferences and one-step params.
 * Sized to align with a knob's dial.
 */
export interface SwitchProps {
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
  title?: string;
}

export function Switch({ checked, onChange, disabled, title }: SwitchProps) {
  return (
    <button
      type="button"
      role="switch"
      aria-checked={checked}
      disabled={disabled}
      title={title}
      onClick={() => onChange(!checked)}
      className={`nodrag switch${checked ? " switch--on" : ""}`}
    />
  );
}
