/**
 * Tab marks for the tabbed node shell, see nodes.css.
 * A dot marks a tab with edited or driven knobs.
 */
import { useShallow } from "zustand/react/shallow";
import { useGraphStore, edgesTargeting, isParamAutomated, midiMappingsForParam } from "@/store";
import type { TabMark } from "@/lib/TabStrip";
import type { ParamDescriptor } from "@/types";

// One mark per group of param ids. Driven beats changed.
// `resetOf` overrides a param's reset value.
export function useTabMarks(
  nodeId: number,
  params: readonly ParamDescriptor[],
  groups: readonly (readonly number[])[],
  resetOf?: (param: ParamDescriptor) => number | undefined
): TabMark[] {
  const byId = (paramId: number) => params.find((p) => p.id === paramId);
  // Booleans, so useShallow keeps the array stable.
  const driven = useGraphStore(
    useShallow((s) =>
      groups.map((ids) =>
        ids.some((paramId) => {
          const port = byId(paramId)?.mappedControlPort;
          return (
            (port !== undefined && edgesTargeting(s, nodeId, port).length > 0) ||
            midiMappingsForParam(s, nodeId, paramId).length > 0 ||
            isParamAutomated(s, nodeId, paramId, false)
          );
        })
      )
    )
  );
  const changed = (paramId: number) => {
    const p = byId(paramId);
    const reset = p && (resetOf?.(p) ?? p.resetValue);
    return p !== undefined && reset !== undefined && Math.abs(p.value - reset) > 1e-6;
  };
  return groups.map((ids, i) => (driven[i] ? "driven" : ids.some(changed) ? "changed" : undefined));
}
