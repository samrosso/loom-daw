/**
 * The color palette grid every Color submenu shares: the canvas node menu
 * (ContextMenu.tsx's NodeColorMenu) and the Arrangement panel's clip, lane
 * and marker menus (ArrangementMenu.tsx). One palette, one look, so a color
 * picked in one place reads the same in the other.
 *
 * The swatch element itself is left to the caller: the canvas menu needs a
 * Radix menu item (keyboard navigation, close on select), the Arrangement
 * menu a plain button. `renderSwatch` defaults to the plain button.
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
  // The color the targets share; null or undefined when they disagree or have none.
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
