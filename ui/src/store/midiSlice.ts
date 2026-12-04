// MIDI controller mapping: MIDI Learn, the mapping list and the MIDI panel.

import * as bridge from "@/bridge";
import type { MidiLearnStateEvent, MidiMapping, MidiTakeoverMode } from "@/types";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface MidiSlice {
  // M-MIDI.3: MIDI Learn, capture only. Push-only (bridge.onMidiLearnState,
  // ~30Hz) — which knob/checkbox, if any, is currently "listening" for the
  // next MIDI message. See ParamKnob (DeviceNode.tsx) for the read side.
  midiLearnState: MidiLearnStateEvent;
  // Every mapping captured so far this session — refetched (not pushed)
  // whenever midiLearnState transitions active -> inactive, i.e. right
  // after a capture, cancel, or timeout. Read by MidiPanel.tsx's mapping
  // table (M-MIDI.7).
  midiMappings: MidiMapping[];

  // M-MIDI.8: push-only (bridge.onMidiControllerUpdate, ~30Hz) — whether a
  // controller message arrived recently, regardless of MIDI Learn state.
  // Drives the toolbar MIDI button's activity LED (TransportBar.tsx's
  // MidiPanelButton). Unlike midiLearnState above this has no "session" —
  // just the backend's already-held-for-a-blink boolean, read straight
  // through.
  midiControllerActive: boolean;

  // M-MIDI.3: right-click "MIDI Learn" on a knob/checkbox — see ParamKnob
  // (DeviceNode.tsx). midiLearnState itself is push-only (see its own
  // field comment above); these just kick a session off/cancel it.
  startMidiLearn: (nodeId: number, paramId: number) => Promise<void>;
  // Post-M-MIDI.11 addition: startMidiLearn's switchInput-target analogue —
  // right-click "MIDI Learn" on a MidiSwitch/AudioSwitch input row
  // (MidiSwitchInputRow/AudioSwitchInputRow).
  startMidiLearnForSwitchInput: (nodeId: number, portId: number) => Promise<void>;
  // Button Macro addition: startMidiLearn's buttonMacro-target analogue —
  // right-click "MIDI Learn" on a ButtonMacroNode.tsx row.
  startMidiLearnForButtonMacro: (nodeId: number, portId: number) => Promise<void>;
  cancelMidiLearn: () => Promise<void>;
  fetchMidiMappings: () => Promise<void>;

  // M-MIDI.5/M-MIDI.6: the yellow depth sub-knob (MidiMappingAmountRow,
  // DeviceNode.tsx) — same live-drag/commit split setEdgeAmountLive/
  // setEdgeAmount already establish for a real Control edge's purple knob.
  // As of M-MIDI.6 the backend distinction is real: setMidiMappingAmount is
  // undo-tracked and persisted, setMidiMappingAmountLive hits
  // previewMidiMappingAmount instead (live-audio-only, no undo step per
  // drag tick).
  setMidiMappingAmount: (mappingId: number, amount: number) => Promise<void>;
  setMidiMappingAmountLive: (mappingId: number, amount: number) => void;
  setMidiMappingUnipolar: (mappingId: number, unipolar: boolean) => Promise<void>;

  // M-MIDI.9: the stepped/boolean-target takeover selector and "Rel" toggle
  // (MidiPanel.tsx) — both discrete commits, no live-preview counterpart
  // (unlike amount above, neither is a drag gesture).
  setMidiMappingTakeoverMode: (mappingId: number, mode: MidiTakeoverMode) => Promise<void>;
  setMidiMappingRelative: (mappingId: number, relative: boolean) => Promise<void>;

  // M-MIDI.10: the note-target "Mom" toggle (MidiPanel.tsx) — same discrete
  // commit shape as setMidiMappingRelative above.
  setMidiMappingMomentary: (mappingId: number, momentary: boolean) => Promise<void>;

  // M-MIDI.7: the mapping panel's per-row "✕"/"Relearn" buttons.
  // removeMidiMapping refetches the list itself afterward (unlike most
  // actions here, its result isn't covered by midiLearnState's own
  // active->inactive refetch, since removing a mapping isn't a learn
  // session). startMidiRelearn's result arrives the same push-only way
  // startMidiLearn's does — see midiLearnState's own field comment.
  removeMidiMapping: (mappingId: number) => Promise<void>;
  startMidiRelearn: (mappingId: number) => Promise<void>;
}

export const createMidiSlice = (set: StoreSet, get: StoreGet): MidiSlice => ({
  midiLearnState: { active: false },
  midiMappings: [],
  midiControllerActive: false,
  startMidiLearn: async (nodeId, paramId) => {
    await bridge.startMidiLearn(nodeId, paramId);
    // midiLearnState itself updates from the next ~30Hz onMidiLearnState
    // push (subscribeToBridgeEvents below), not from this call's own
    // result — same "push is authoritative" shape every other live-readout
    // slice in this store already follows.
  },

  startMidiLearnForSwitchInput: async (nodeId, portId) => {
    await bridge.startMidiLearnForSwitchInput(nodeId, portId);
    // Same "push is authoritative" contract as startMidiLearn above.
  },

  startMidiLearnForButtonMacro: async (nodeId, portId) => {
    await bridge.startMidiLearnForButtonMacro(nodeId, portId);
    // Same "push is authoritative" contract as startMidiLearn above.
  },

  cancelMidiLearn: async () => {
    await bridge.cancelMidiLearn();
  },

  fetchMidiMappings: async () => {
    const mappings = await bridge.getMidiMappings();
    set({ midiMappings: mappings });
  },

  setMidiMappingAmount: async (mappingId, amount) => {
    await bridge.setMidiMappingAmount(mappingId, amount);
    // setMidiMappingAmountLive already patched this mapping's amount
    // optimistically - same rationale setEdgeAmount's own comment gives for
    // not re-fetching the whole list here.
  },

  setMidiMappingAmountLive: (mappingId, amount) => {
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, amount })),
    }));
    void bridge.previewMidiMappingAmount(mappingId, amount);
  },

  setMidiMappingUnipolar: async (mappingId, unipolar) => {
    await bridge.setMidiMappingUnipolar(mappingId, unipolar);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, unipolar })),
    }));
  },

  setMidiMappingTakeoverMode: async (mappingId, mode) => {
    await bridge.setMidiMappingTakeoverMode(mappingId, mode);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, takeoverMode: mode })),
    }));
  },

  setMidiMappingRelative: async (mappingId, relative) => {
    await bridge.setMidiMappingRelative(mappingId, relative);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, relative })),
    }));
  },

  setMidiMappingMomentary: async (mappingId, momentary) => {
    await bridge.setMidiMappingMomentary(mappingId, momentary);
    set((s) => ({
      midiMappings: s.midiMappings.map((m) => (m.id !== mappingId ? m : { ...m, momentary })),
    }));
  },

  removeMidiMapping: async (mappingId) => {
    await bridge.removeMidiMapping(mappingId);
    await get().fetchMidiMappings();
  },

  startMidiRelearn: async (mappingId) => {
    await bridge.startMidiRelearn(mappingId);
    // midiLearnState (including relearnMappingId) updates from the next
    // onMidiLearnState push, same "push is authoritative" contract
    // startMidiLearn's own comment documents.
  },
});
