/**
 * Per-session view state for Sequencer nodes: which lens each node's step
 * lane shows, and the step clipboard the editor's Copy/Paste share across
 * nodes. Kept out of the project file on purpose (a decision taken with the
 * plan): a lens is how you look at a pattern, not part of it. Survives a
 * node remount and a canvas scope change, unlike the useState toggles the
 * node used before; dropped on app restart.
 */
import { create } from "zustand";
import type { ValueRow, StepClip } from "@/nodes/sequencerEdit";

interface SequencerViewState {
  lens: Record<number, ValueRow>;
  clip: StepClip | null;
  setLens: (nodeId: number, lens: ValueRow) => void;
  setClip: (clip: StepClip | null) => void;
}

export const DEFAULT_LENS: ValueRow = "velocity";

export const useSequencerView = create<SequencerViewState>((set) => ({
  lens: {},
  clip: null,
  setLens: (nodeId, lens) => set((s) => ({ lens: { ...s.lens, [nodeId]: lens } })),
  setClip: (clip) => set({ clip }),
}));
