/**
 * Sequencer view state. Lens and panel zoom save on the node.
 * The clipboard is session only. No undo step for either.
 */
import { useCallback, useMemo } from "react";
import { create } from "zustand";
import { useGraphStore } from "@/store";
import { VALUE_ROWS, type ValueRow, type StepClip } from "@/nodes/sequencerEdit";

interface SequencerClipboardState {
  clip: StepClip | null;
  setClip: (clip: StepClip | null) => void;
}

export const useSequencerView = create<SequencerClipboardState>((set) => ({
  clip: null,
  setClip: (clip) => set({ clip }),
}));

export interface SequencerSavedView {
  lens: ValueRow;
  // Panel cell width in px. Null means Fit.
  cellW: number | null;
}

export const DEFAULT_SEQUENCER_VIEW: SequencerSavedView = { lens: "velocity", cellW: null };

// Falls back field by field for old projects.
export function parseSequencerView(raw: string | undefined): SequencerSavedView {
  if (!raw) return DEFAULT_SEQUENCER_VIEW;
  let parsed: unknown;
  try {
    parsed = JSON.parse(raw);
  } catch {
    return DEFAULT_SEQUENCER_VIEW;
  }
  if (typeof parsed !== "object" || parsed === null) return DEFAULT_SEQUENCER_VIEW;
  const o = parsed as Record<string, unknown>;
  const lens = VALUE_ROWS.find((r) => r === o.lens) ?? DEFAULT_SEQUENCER_VIEW.lens;
  const cellW = typeof o.cellW === "number" && Number.isFinite(o.cellW) && o.cellW > 0 ? o.cellW : null;
  return { lens, cellW };
}

function savedViewOf(nodeId: number): string | undefined {
  return useGraphStore.getState().nodes.find((n) => Number(n.id) === nodeId)?.data.editorView;
}

export function useSequencerSavedView(
  nodeId: number,
): [SequencerSavedView, (patch: Partial<SequencerSavedView>) => void] {
  const raw = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId)?.data.editorView);
  const setEditorView = useGraphStore((s) => s.setEditorView);
  const view = useMemo(() => parseSequencerView(raw), [raw]);
  // Node lane and dock panel both write: merge onto the latest.
  const save = useCallback(
    (patch: Partial<SequencerSavedView>) => {
      const next = { ...parseSequencerView(savedViewOf(nodeId)), ...patch };
      void setEditorView(nodeId, JSON.stringify(next));
    },
    [nodeId, setEditorView],
  );
  return [view, save];
}
