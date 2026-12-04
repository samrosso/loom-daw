/**
 * The time grid behind the Arrangement lanes and the docked Audio Loop
 * editor: bars, beats and finer steps as stacked gradients, not one element
 * per line, so a long song stays cheap at any zoom. Each level fades in as
 * the zoom gives it room (gridLevels). The gradients repeat from the
 * element's left edge, so a song with time signature changes draws one
 * element per meter run (ArrangementTimeline), each with its own bar length.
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
