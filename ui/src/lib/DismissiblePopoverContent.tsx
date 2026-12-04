/**
 * Popover.Content that closes on any outside press.
 * Radix waits for a click, and the canvas swallows mousedown.
 */
import { useEffect, useRef, useState, type ComponentProps } from "react";
import * as Popover from "@radix-ui/react-popover";

type Props = ComponentProps<typeof Popover.Content> & { onClose: () => void };

export function DismissiblePopoverContent({ onClose, children, ...props }: Props) {
  const [node, setNode] = useState<HTMLDivElement | null>(null);
  const pressedOutside = useRef(false);
  const latestClose = useRef(onClose);
  latestClose.current = onClose;

  useEffect(() => {
    if (!node) return;
    pressedOutside.current = false;
    const onPointerDown = (e: PointerEvent) => {
      if (!(e.target instanceof Element) || node.contains(e.target)) return;
      // Own trigger toggles itself. Nested menus are portaled poppers.
      if (e.target.closest(`[aria-controls="${node.id}"], [data-radix-popper-content-wrapper]`)) return;
      pressedOutside.current = true;
      latestClose.current();
    };
    window.addEventListener("pointerdown", onPointerDown, true);
    return () => window.removeEventListener("pointerdown", onPointerDown, true);
  }, [node]);

  return (
    <Popover.Content
      {...props}
      ref={setNode}
      // Refocusing the trigger would steal the outside press's focus.
      onCloseAutoFocus={(e) => pressedOutside.current && e.preventDefault()}
    >
      {children}
    </Popover.Content>
  );
}
