/**
 * Subgraph freeze: which canvas edits a frozen set refuses, mirrored from
 * ProjectController's freezeLocksEdge/isNodeFrozen so React Flow can refuse
 * them up front. The backend refuses them too; this only keeps the canvas
 * from showing an edit that never happened (a wire snapping on, a node
 * vanishing on Delete).
 */
import type { NodeDescriptor } from "@/types";

export function isFrozen(d: NodeDescriptor | undefined): boolean {
  return d?.frozenBy !== undefined;
}

// A wire is locked when it feeds a frozen node, or leaves a frozen member
// other than the set's target.
export function freezeLocksEdge(from: NodeDescriptor | undefined, to: NodeDescriptor | undefined): boolean {
  if (isFrozen(to)) return true;
  return from !== undefined && isFrozen(from) && from.frozenBy !== from.id;
}

// Whether a node can be a freeze target: not frozen yet, has an audio out.
// The backend checks the rest and says why in the dialog.
export function canFreeze(d: NodeDescriptor | undefined): boolean {
  return !!d && !isFrozen(d) && d.ports.some((p) => p.kind === "audio" && p.direction === "out");
}

// Multi-selection Freeze: one target per sink, a freezable selected node
// that reaches no other freezable selected node downstream. Each target's
// freeze then takes its own exclusive upstream, so a chain selected end to
// end freezes once. Walks the canvas edges at face value: a group is one
// vertex, tunnels are not followed.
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
