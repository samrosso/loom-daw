/**
 * Tab strip of the tabbed node shell, see nodes.css.
 * A dot marks a tab with edited or driven knobs.
 */
import { useShallow } from "zustand/react/shallow";
import { useGraphStore, edgesTargeting, isParamAutomated, midiMappingsForParam } from "@/store";
import type { ParamDescriptor } from "@/types";

export type TabMark = "changed" | "driven" | undefined;

export interface NodeTab<T extends string> {
  id: T;
  label: string;
  title: string;
  mark?: TabMark;
}

export function NodeTabs<T extends string>({
  tabs,
  value,
  onChange,
}: {
  tabs: readonly NodeTab<T>[];
  value: T;
  onChange: (id: T) => void;
}) {
  return (
    <div className="tabbed-node__tabs" role="tablist">
      {tabs.map((t) => (
        <button
          key={t.id}
          type="button"
          role="tab"
          aria-selected={value === t.id}
          title={t.mark === "driven" ? `${t.title}: modulated` : t.mark === "changed" ? `${t.title}: edited` : t.title}
          onClick={() => onChange(t.id)}
          className={`nodrag tabbed-node__tab${value === t.id ? " tabbed-node__tab--on" : ""}`}
        >
          {t.label}
          {t.mark && <span className={`tabbed-node__tab-mark tabbed-node__tab-mark--${t.mark}`} />}
        </button>
      ))}
    </div>
  );
}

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
