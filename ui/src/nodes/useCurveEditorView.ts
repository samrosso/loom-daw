/**
 * Curve editor toolbar state, saved on the node.
 * No undo step. The store is the only copy.
 */
import { useGraphStore } from "@/store";
import { DEFAULT_GRID_LABEL, GRID_DIVISION_OPTIONS } from "@/nodes/curveLfoEditorMath";

export interface CurveEditorView {
  grid: string;
  snap: boolean;
  snapY: boolean;
  linkEnds: boolean;
  paint: boolean;
}

export const DEFAULT_CURVE_EDITOR_VIEW: CurveEditorView = {
  grid: DEFAULT_GRID_LABEL,
  snap: true,
  snapY: false,
  linkEnds: false,
  paint: false,
};

// Falls back field by field for old projects.
export function parseCurveEditorView(raw: string | undefined): CurveEditorView {
  if (!raw) return DEFAULT_CURVE_EDITOR_VIEW;
  let parsed: unknown;
  try {
    parsed = JSON.parse(raw);
  } catch {
    return DEFAULT_CURVE_EDITOR_VIEW;
  }
  if (typeof parsed !== "object" || parsed === null) return DEFAULT_CURVE_EDITOR_VIEW;
  const o = parsed as Record<string, unknown>;
  const bool = (key: keyof CurveEditorView) =>
    typeof o[key] === "boolean" ? (o[key] as boolean) : (DEFAULT_CURVE_EDITOR_VIEW[key] as boolean);
  const grid =
    typeof o.grid === "string" && GRID_DIVISION_OPTIONS.some((g) => g.label === o.grid)
      ? o.grid
      : DEFAULT_CURVE_EDITOR_VIEW.grid;
  return { grid, snap: bool("snap"), snapY: bool("snapY"), linkEnds: bool("linkEnds"), paint: bool("paint") };
}

export function useCurveEditorView(nodeId: number): [CurveEditorView, (patch: Partial<CurveEditorView>) => void] {
  const raw = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId)?.data.editorView);
  const setEditorView = useGraphStore((s) => s.setEditorView);
  const view = parseCurveEditorView(raw);
  const update = (patch: Partial<CurveEditorView>) => {
    void setEditorView(nodeId, JSON.stringify({ ...view, ...patch }));
  };
  return [view, update];
}
