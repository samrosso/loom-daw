/**
 * The palette grid shared by every Color submenu.
 * Callers supply swatches: Radix items need their own.
 */
import { Fragment, useEffect, useRef, type CSSProperties, type ReactNode, type RefObject } from "react";
import { NODE_COLOR_PALETTE } from "@/lib/nodeColor";

export interface ColorSwatchProps {
  hex: string;
  className: string;
  style: CSSProperties;
  onPick: () => void;
}

function ButtonSwatch({ hex, className, style, onPick }: ColorSwatchProps) {
  return <button type="button" className={className} style={style} onClick={onPick} aria-label={hex} title={hex} />;
}

export function ColorSwatchGrid({
  current,
  onPick,
  renderSwatch = ButtonSwatch,
}: {
  // Null or undefined when targets disagree or have none.
  current: string | null | undefined;
  onPick: (hex: string) => void;
  renderSwatch?: (props: ColorSwatchProps) => ReactNode;
}) {
  const active = current?.toLowerCase();
  return (
    <div className="context-menu__color-grid">
      {NODE_COLOR_PALETTE.map((hex) => (
        <Fragment key={hex}>
          {renderSwatch({
            hex,
            className: `context-menu__color-swatch ${hex === active ? "context-menu__color-swatch--active" : ""}`,
            style: { "--swatch-color": hex } as CSSProperties,
            onPick: () => onPick(hex),
          })}
        </Fragment>
      ))}
    </div>
  );
}

// Native input events only preview. The change event commits.
// So a picker drag is one undo step.
// Unmounting commits a pending preview, without onChosen.
// Callers open the picker with `inputRef.current.click()`.
export function CustomColorInput({
  inputRef,
  current,
  onPick,
  onPreview,
  onChosen,
}: {
  inputRef: RefObject<HTMLInputElement | null>;
  current: string | null | undefined;
  onPick: (hex: string) => void;
  onPreview?: (hex: string) => void;
  onChosen?: () => void;
}) {
  const pending = useRef<string | null>(null);
  const latestPick = useRef(onPick);
  latestPick.current = onPick;
  const latestChosen = useRef(onChosen);
  latestChosen.current = onChosen;

  useEffect(() => {
    const input = inputRef.current;
    if (!input) return;
    const onChange = () => {
      pending.current = null;
      latestPick.current(input.value);
      latestChosen.current?.();
    };
    input.addEventListener("change", onChange);
    return () => {
      input.removeEventListener("change", onChange);
      if (pending.current) latestPick.current(pending.current);
    };
  }, [inputRef]);

  return (
    <input
      ref={inputRef}
      type="color"
      className="context-menu__color-custom-input"
      defaultValue={current ?? "#3b82f6"}
      onInput={(e) => {
        pending.current = e.currentTarget.value;
        onPreview?.(e.currentTarget.value);
      }}
      aria-label="Custom color"
    />
  );
}
