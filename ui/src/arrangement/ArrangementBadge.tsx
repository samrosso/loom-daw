/**
 * Header badge on switches and Piano Rolls with lanes.
 * "LIVE" means a manual pick detached the lane.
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
