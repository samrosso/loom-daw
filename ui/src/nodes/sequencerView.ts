/**
 * Session-only Sequencer view state: lens, panel zoom, clipboard.
 * Deliberately not saved. Survives remounts, not restarts.
 */
import { create } from "zustand";
import type { ValueRow, StepClip } from "@/nodes/sequencerEdit";

interface SequencerViewState {
  lens: Record<number, ValueRow>;
  // Panel cell width in px. Absent means Fit.
  cellW: Record<number, number>;
  clip: StepClip | null;
  setLens: (nodeId: number, lens: ValueRow) => void;
  setCellW: (nodeId: number, cellW: number | null) => void;
  setClip: (clip: StepClip | null) => void;
}

export const DEFAULT_LENS: ValueRow = "velocity";

export const useSequencerView = create<SequencerViewState>((set) => ({
  lens: {},
  cellW: {},
  clip: null,
  setLens: (nodeId, lens) => set((s) => ({ lens: { ...s.lens, [nodeId]: lens } })),
  setCellW: (nodeId, cellW) =>
    set((s) => {
      const next = { ...s.cellW };
      if (cellW === null) delete next[nodeId];
      else next[nodeId] = cellW;
      return { cellW: next };
    }),
  setClip: (clip) => set({ clip }),
}));
