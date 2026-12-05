/**
 * Session-only Sequencer view state: lens and clipboard.
 * Deliberately not saved. Survives remounts, not restarts.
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
