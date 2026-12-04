/**
 * The small header badge a MidiSwitch/AudioSwitch or a Piano Roll shows
 * while it has an Arrangement lane: "Arrangement" in the shared green
 * "selected" look, "LIVE" while a live manual pick has detached a switch's
 * lane. Renders nothing for a node outside the arrangement.
 *
 * Both selectors return a primitive (a boolean), so they are reference
 * stable, per conventions.md's selector rule.
 */
import { useGraphStore } from "@/store";

export function ArrangementBadge({ nodeId }: { nodeId: number }) {
  const inArrangement = useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "switch" && l.nodeId === nodeId));
  const pianoRoll = useGraphStore((s) => s.arrangement.lanes.some((l) => l.kind === "pianoRoll" && l.nodeId === nodeId));
  const detached = useGraphStore((s) => s.arrangementLive.detachedNodeIds.includes(nodeId));
  if (!inArrangement && !pianoRoll) return null;

  return (
    <span
      className="arrangement-badge chip-button chip-button--selected"
      title={
        pianoRoll
          ? "Plays its notes once on the song timeline, no loop"
          : detached
            ? "Detached from the arrangement by a live pick until Stop"
            : "Follows the Arrangement panel"
      }
    >
      {detached ? "LIVE" : "Arrangement"}
    </span>
  );
}
