/**
 * An on/off switch: a small track with a sliding thumb, in the accent when on.
 * Every on/off preference in the app is one, in a node or in Settings.
 * The boolean control of a node's param grid (ParamKnob's one-step stepped
 * branch, DeviceNode.tsx), sized to sit on the same line as a knob's dial.
 * Same dependency-free shape as lib/Checkbox.tsx.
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
