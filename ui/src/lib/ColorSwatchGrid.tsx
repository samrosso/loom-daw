/**
 * The palette grid shared by every Color submenu.
 * Callers supply swatches: Radix items need their own.
 */
import { Fragment, type CSSProperties, type ReactNode } from "react";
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
