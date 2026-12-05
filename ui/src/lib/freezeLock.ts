/**
 * Mirrors ProjectController's freezeLocksEdge and isNodeFrozen.
 * The backend also refuses. This avoids phantom edits.
 */
import type { NodeDescriptor } from "@/types";

export function isFrozen(d: NodeDescriptor | undefined): boolean {
  return d?.frozenBy !== undefined;
}

// Locked: feeds a frozen node, or leaves non-target member.
export function freezeLocksEdge(from: NodeDescriptor | undefined, to: NodeDescriptor | undefined): boolean {
  if (isFrozen(to)) return true;
  return from !== undefined && isFrozen(from) && from.frozenBy !== from.id;
}

// Not frozen and has audio out. Backend checks the rest.
export function canFreeze(d: NodeDescriptor | undefined): boolean {
  return !!d && !isFrozen(d) && d.ports.some((p) => p.kind === "audio" && p.direction === "out");
}

// One target per sink, so a chain freezes once.
// Groups count as one vertex. Tunnels are not followed.
export function freezeTargets(
  ids: readonly number[],
  nodes: readonly { id: string; data: NodeDescriptor }[],
  edges: readonly { source: string; target: string }[]
): number[] {
  const byId = new Map(nodes.map((n) => [n.id, n.data]));
  const freezable = ids.filter((id) => canFreeze(byId.get(String(id))));
  const selected = new Set(freezable.map(String));
  const out = new Map<string, string[]>();
  for (const e of edges) {
    const list = out.get(e.source);
    if (list) list.push(e.target);
    else out.set(e.source, [e.target]);
  }
  const reachesSelected = (start: string) => {
    const seen = new Set([start]);
    const stack = [start];
    while (stack.length > 0) {
      for (const next of out.get(stack.pop()!) ?? []) {
        if (selected.has(next)) return true;
        if (!seen.has(next)) {
          seen.add(next);
          stack.push(next);
        }
      }
    }
    return false;
  };
  return freezable.filter((id) => !reachesSelected(String(id)));
}
