/**
 * Time grid as stacked gradients, cheap at any zoom.
 * Gradients repeat from the left edge.
 * So each meter run needs its own element.
 */
import { gridLevels } from "@/arrangement/arrangementMath";

export function arrangementGridStyle(pxPerBeat: number, beatsPerBar = 4, unitBeats = 1): React.CSSProperties {
  return {
    backgroundImage: gridLevels(pxPerBeat, beatsPerBar, unitBeats)
      .map(
        ({ px, alpha }) =>
          `repeating-linear-gradient(to right, oklch(var(--loom-color-neutral-100) / ${alpha.toFixed(3)}) 0 1px, transparent 1px ${px}px)`
      )
      .join(", "),
  };
}
