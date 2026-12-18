// Kind-specific node edits and Note, Meter, Piano Roll display.

import * as bridge from "@/bridge";
import {
  RATE_PARAM_ID,
  rescalePattern,
  stepLengthBeatsForRateIndex,
} from "@/nodes/sequencerShared";
import type {
  AudioLoopTrackDescriptor,
  CurveLfoPoint,
  MidiNoteDescriptor,
  MidiSwitchInputWeight,
  MidiSwitchRotationStep,
  PianoRollLane,
  PortKind,
} from "@/types";
import { patchNodeDescriptor, applyNodePatch, nodePatchState, withName, renamePorts } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";
import { withNoteIds } from "@/lib/noteIds";

export interface NodeEditsSlice {
  // knobIndex is 1-based. Removal renumbers higher knobs.
  addMacroKnob: (nodeId: number) => Promise<void>;
  // Math node: add or drop the highest input.
  addMathInput: (nodeId: number) => Promise<void>;
  removeMathInput: (nodeId: number) => Promise<void>;
  // MIDI Splitter: grow, or remove one output and renumber the rest.
  addMidiSplitterOutput: (nodeId: number) => Promise<void>;
  removeMidiSplitterOutput: (nodeId: number, portId: number) => Promise<void>;
  removeMacroKnob: (nodeId: number, knobIndex: number) => Promise<void>;
  renameMacroKnob: (nodeId: number, knobIndex: number, name: string) => Promise<void>;
  renameMacroNode: (nodeId: number, name: string) => Promise<void>;

  // buttonId is permanent. Removal never renumbers.
  addButtonMacroButton: (nodeId: number) => Promise<void>;
  removeButtonMacroButton: (nodeId: number, buttonId: number) => Promise<void>;
  renameButtonMacroButton: (nodeId: number, buttonId: number, name: string) => Promise<void>;
  // Live only: no undo, no refresh().
  pressButtonMacroButton: (nodeId: number, buttonId: number, down: boolean) => Promise<void>;

  setPianoRollNotes: (nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number) => Promise<void>;
  // Optimistic, then backend patch: mod lanes add ports.
  setPianoRollLanes: (nodeId: number, lanes: PianoRollLane[]) => Promise<void>;
  importPianoRollMidi: (nodeId: number, path?: string) => Promise<void>;
  exportPianoRollMidi: (nodeId: number) => Promise<void>;
  setSequencerSteps: (nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number) => Promise<void>;
  setSequencerRate: (nodeId: number, rateIndex: number) => Promise<void>;
  // False when the backend refuses the hits.
  setDrumPatternSteps: (nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number) => Promise<boolean>;
  setDrumPatternRate: (nodeId: number, rateIndex: number) => Promise<void>;
  setMidiSwitchState: (
    nodeId: number,
    mode: number,
    gridNumerator: number,
    gridDenominator: number,
    rotation: MidiSwitchRotationStep[],
    weights: MidiSwitchInputWeight[],
  ) => Promise<void>;
  setCurveLfoPoints: (nodeId: number, points: CurveLfoPoint[]) => Promise<void>;
  setOscillatorWaveform: (nodeId: number, points: CurveLfoPoint[]) => Promise<void>;
  // Custom transfer curve, see bridge.setSaturationCurve.
  setSaturationCurve: (nodeId: number, points: CurveLfoPoint[]) => Promise<void>;
  queueMidiSwitchInput: (nodeId: number, inputPort: number) => Promise<void>;
  // removeMidiSwitchInput can rename surviving inputs.
  addMidiSwitchInput: (nodeId: number) => Promise<void>;
  removeMidiSwitchInput: (nodeId: number, portId: number) => Promise<void>;
  // AudioSwitch equivalents.
  setAudioSwitchState: (
    nodeId: number,
    mode: number,
    gridNumerator: number,
    gridDenominator: number,
    rotation: MidiSwitchRotationStep[],
    weights: MidiSwitchInputWeight[],
  ) => Promise<void>;
  queueAudioSwitchInput: (nodeId: number, inputPort: number) => Promise<void>;
  addAudioSwitchInput: (nodeId: number) => Promise<void>;
  removeAudioSwitchInput: (nodeId: number, portId: number) => Promise<void>;
  // Empty restores the default name.
  renameSwitchInput: (nodeId: number, portId: number, name: string) => Promise<void>;
  // removeMixerInput renumbers ids, not just names.
  addMixerInput: (nodeId: number) => Promise<void>;
  removeMixerInput: (nodeId: number, portId: number) => Promise<void>;
  renameMixerInput: (nodeId: number, portId: number, name: string) => Promise<void>;
  // removeAudioLoopTrack can renumber port ids and names.
  addAudioLoopTrack: (nodeId: number) => Promise<void>;
  removeAudioLoopTrack: (nodeId: number, portId: number) => Promise<void>;
  // Replaces the whole track and clip arrangement.
  setAudioLoopTracks: (nodeId: number, tracks: AudioLoopTrackDescriptor[], loopLengthBeats: number) => Promise<void>;

  // Note edits patch locally, then syncState(). No port changes.
  setNoteText: (nodeId: number, text: string) => Promise<void>;
  // Tunnels: false when refused. A retype can drop cables.
  setTunnelChannel: (nodeId: number, channel: string) => Promise<boolean>;
  renameTunnelChannel: (nodeId: number, name: string) => Promise<boolean>;
  setTunnelKind: (nodeId: number, kind: PortKind) => Promise<boolean>;
  setNoteStyle: (nodeId: number, fontSize: number, color: string) => Promise<void>;
  setNoteSize: (nodeId: number, width: number, height: number) => Promise<void>;

  setMeterSize: (nodeId: number, width: number, height: number) => Promise<void>;
  setPianoRollSize: (nodeId: number, width: number, height: number) => Promise<void>;
  setPianoRollScroll: (nodeId: number, x: number, y: number) => Promise<void>;
  // Editor view-state JSON, see types.ts editorView.
  setEditorView: (nodeId: number, view: string) => Promise<void>;

  // "" means None. The caller shows any error inline.
  setPianoInputDevice: (
    nodeId: number,
    identifier: string,
  ) => Promise<{ ok: boolean; error?: string }>;
  // The same for MIDI Output.
  setMidiOutputDevice: (
    nodeId: number,
    identifier: string,
  ) => Promise<{ ok: boolean; error?: string; superseded?: boolean }>;
}

// The backend refuses silently, so never patch these.
function refuseFrozen(set: StoreSet, get: StoreGet, nodeId: number): boolean {
  if (get().nodes.find((n) => Number(n.id) === nodeId)?.data.frozenBy === undefined) return false;
  set({ lastError: "That node is frozen. Unfreeze it first." });
  return true;
}

export const createNodeEditsSlice = (set: StoreSet, get: StoreGet): NodeEditsSlice => ({
  // Renumbering is unpredictable here, so apply the NodePatch.
  addMathInput: async (nodeId) => {
    const patch = await bridge.addMathInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another input (8 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  addMidiSplitterOutput: async (nodeId) => {
    const patch = await bridge.addMidiSplitterOutput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another output (8 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeMidiSplitterOutput: async (nodeId, portId) => {
    const patch = await bridge.removeMidiSplitterOutput(nodeId, portId);
    if (!patch) {
      set({ lastError: "Could not remove that output (a MIDI Splitter keeps at least two)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // Renumbered params may move automation lanes.
    void get().fetchArrangement();
  },

  removeMathInput: async (nodeId) => {
    const patch = await bridge.removeMathInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not remove that input (a Math node keeps at least two)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // A lane on that knob may have changed.
    void get().fetchArrangement();
  },

  addMacroKnob: async (nodeId) => {
    const patch = await bridge.addMacroKnob(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another knob (16 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeMacroKnob: async (nodeId, knobIndex) => {
    const patch = await bridge.removeMacroKnob(nodeId, knobIndex);
    if (!patch) {
      set({ lastError: "Could not remove that knob (a Macro keeps at least one)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // A lane or mapping on that knob may change.
    void get().fetchArrangement();
    void get().fetchMidiMappings();
  },

  // Renames patch exactly. Port and param ids equal knobIndex.
  renameMacroKnob: async (nodeId, knobIndex, name) => {
    set((s) => ({
      nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
        ...d,
        ports: renamePorts(
          d.ports,
          (p) => p.id === knobIndex && p.kind === "control" && p.direction === "out",
          () => name
        ),
        params: d.params.map((p) => (p.id === knobIndex ? { ...p, name } : p)),
      })),
    }));
    await bridge.renameMacroKnob(nodeId, knobIndex, name);
    await get().syncState();
  },

  renameMacroNode: async (nodeId, name) => {
    set((s) => ({ nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => withName(d, name)) }));
    await bridge.renameMacroNode(nodeId, name);
    await get().syncState();
  },

  // Button Macro, same NodePatch shape as Macro.
  addButtonMacroButton: async (nodeId) => {
    const patch = await bridge.addButtonMacroButton(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another button (16 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeButtonMacroButton: async (nodeId, buttonId) => {
    const patch = await bridge.removeButtonMacroButton(nodeId, buttonId);
    if (!patch) {
      set({ lastError: "Could not remove that button (a Button Macro keeps at least one)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  // Port ids are 2n-1 control and 2n MIDI.
  renameButtonMacroButton: async (nodeId, buttonId, name) => {
    const controlPortId = 2 * buttonId - 1;
    const midiPortId = 2 * buttonId;
    set((s) => ({
      nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
        ...d,
        buttonMacroButtons: d.buttonMacroButtons?.map((b) => (b.id === buttonId ? { ...b, name } : b)),
        ports: renamePorts(
          d.ports,
          (p) =>
            (p.id === controlPortId && p.kind === "control") || (p.id === midiPortId && p.kind === "midi"),
          (p) => (p.kind === "midi" ? `${name} (MIDI)` : name)
        ),
      })),
    }));
    await bridge.renameButtonMacroButton(nodeId, buttonId, name);
    await get().syncState();
  },

  pressButtonMacroButton: async (nodeId, buttonId, down) => {
    // Live performance state: no patch, no refresh().
    await bridge.pressButtonMacroButton(nodeId, buttonId, down);
  },

  setPianoRollNotes: async (nodeId, rawNotes, patternLengthBeats) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // Ids match what the backend would assign.
    const notes = withNoteIds(rawNotes);
    // Patch first for instant feedback. Clamp matches the backend.
    const clampedLength = Math.max(0.0625, patternLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setPianoRollNotes(nodeId, notes, clampedLength);
    // The patch is complete, so syncState() suffices.
    await get().syncState();
  },

  setPianoRollLanes: async (nodeId, lanes) => {
    if (refuseFrozen(set, get, nodeId)) return;
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, pianoRollLanes: lanes } })),
    }));
    const patch = await bridge.setPianoRollLanes(nodeId, lanes);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    await get().syncState();
  },

  importPianoRollMidi: async (nodeId, path) => {
    // Notes exist only backend-side, so apply its NodePatch.
    // `path` set: a dropped file, no dialog.
    const patch = path ? await bridge.importPianoRollMidi(nodeId, path) : await bridge.importPianoRollMidi(nodeId);
    if (!patch) {
      set({ lastError: "Failed to import the MIDI file — cancelled, unreadable, or no notes found." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  exportPianoRollMidi: async (nodeId) => {
    // Export changes nothing. Only surface failure.
    const ok = await bridge.exportPianoRollMidi(nodeId);
    if (!ok) {
      set({ lastError: "Failed to export the MIDI file — cancelled, or the destination couldn't be written." });
    }
  },

  setSequencerSteps: async (nodeId, notes, patternLengthBeats) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // Optimistic, like setPianoRollNotes.
    const clampedLength = Math.max(0.0625, patternLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setSequencerSteps(nodeId, notes, clampedLength);
    await get().syncState();
  },

  setSequencerRate: async (nodeId, rateIndex) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // Mirrors the backend rescale, avoiding an inconsistent frame.
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    const rateParam = node?.data.params.find((p) => p.id === RATE_PARAM_ID);
    const oldStepBeats = stepLengthBeatsForRateIndex(rateParam?.value);
    const newStepBeats = stepLengthBeatsForRateIndex(rateIndex);

    if (node?.data.notes) {
      const rescaled = rescalePattern(node.data.notes, node.data.patternLengthBeats ?? 0, oldStepBeats, newStepBeats);
      set((s) => ({
        nodes: s.nodes.map((n) =>
          Number(n.id) !== nodeId
            ? n
            : {
                ...n,
                data: {
                  ...n.data,
                  notes: rescaled.notes,
                  patternLengthBeats: rescaled.patternLengthBeats,
                  params: n.data.params.map((p) => (p.id === RATE_PARAM_ID ? { ...p, value: rateIndex } : p)),
                },
              }
        ),
      }));
    }

    await bridge.setSequencerRate(nodeId, rateIndex);
    await get().syncState();
  },

  setDrumPatternSteps: async (nodeId, notes, patternLengthBeats) => {
    // A refusal is undone by syncState() below.
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats } }
      ),
    }));
    const ok = await bridge.setDrumPatternSteps(nodeId, notes, patternLengthBeats);
    if (!ok) {
      // Refetch so the refused hits disappear.
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    }
    await get().syncState();
    return ok;
  },

  setDrumPatternRate: async (nodeId, rateIndex) => {
    // The backend rescales hits, so take the whole node.
    const changed = await bridge.setDrumPatternRate(nodeId, rateIndex);
    if (changed) {
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    }
    await get().syncState();
  },

  setMidiSwitchState: async (nodeId, mode, gridNumerator, gridDenominator, rotation, weights) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // Mode and grid are patched by setParam.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, rotation, weights } })),
    }));
    await bridge.setMidiSwitchState(nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    await get().syncState();
  },

  setCurveLfoPoints: async (nodeId, points) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // Optimistic, like setPianoRollNotes.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, curvePoints: points } })),
    }));
    await bridge.setCurveLfoPoints(nodeId, points);
    await get().syncState();
  },

  setOscillatorWaveform: async (nodeId, points) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // No port change, so no refresh().
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, oscillatorWaveform: points } },
      ),
    }));
    await bridge.setOscillatorWaveform(nodeId, points);
    await get().syncState();
  },

  setSaturationCurve: async (nodeId, points) => {
    if (refuseFrozen(set, get, nodeId)) return;
    // The backend may refuse; syncState() restores its curve.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, curvePoints: points } })),
    }));
    await bridge.setSaturationCurve(nodeId, points);
    await get().syncState();
  },

  queueMidiSwitchInput: async (nodeId, inputPort) => {
    // Live scheduling state. The next push reports it.
    await bridge.queueMidiSwitchInput(nodeId, inputPort);
  },

  // Port changes are unpredictable here, so apply the NodePatch.
  addMidiSwitchInput: async (nodeId) => {
    const patch = await bridge.addMidiSwitchInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another MIDI Clips input (8 is the maximum)." });
      return;
    }
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
  },

  removeMidiSwitchInput: async (nodeId, portId) => {
    const patch = await bridge.removeMidiSwitchInput(nodeId, portId);
    if (!patch) {
      set({ lastError: "Could not remove that input (a MIDI Clips node keeps at least one)." });
      return;
    }
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
    // Input clips on that port fell back to Auto.
    void get().fetchArrangement();
  },

  // AudioSwitch equivalents of the above.
  setAudioSwitchState: async (nodeId, mode, gridNumerator, gridDenominator, rotation, weights) => {
    if (refuseFrozen(set, get, nodeId)) return;
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, rotation, weights } })),
    }));
    await bridge.setAudioSwitchState(nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    await get().syncState();
  },

  queueAudioSwitchInput: async (nodeId, inputPort) => {
    // Live scheduling state only.
    await bridge.queueAudioSwitchInput(nodeId, inputPort);
  },

  addAudioSwitchInput: async (nodeId) => {
    const patch = await bridge.addAudioSwitchInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another Audio Clips input (8 is the maximum)." });
      return;
    }
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
  },

  removeAudioSwitchInput: async (nodeId, portId) => {
    const patch = await bridge.removeAudioSwitchInput(nodeId, portId);
    if (!patch) {
      set({ lastError: "Could not remove that input (an Audio Clips node keeps at least one)." });
      return;
    }
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
    // Input clips on that port fell back to Auto.
    void get().fetchArrangement();
  },

  // The backend resolves empty names, so no optimistic patch.
  renameSwitchInput: async (nodeId, portId, name) => {
    const patch = await bridge.renameSwitchInput(nodeId, portId, name);
    if (!patch) {
      set({ lastError: "Could not rename that input." });
      return;
    }
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
  },

  // Removal renumbers ids. The patch carries re-pointed wires.
  addMixerInput: async (nodeId) => {
    const patch = await bridge.addMixerInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another Mixer input (16 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeMixerInput: async (nodeId, portId) => {
    const patch = await bridge.removeMixerInput(nodeId, portId);
    if (!patch) {
      set({ lastError: "Could not remove that input (a Mixer keeps at least two)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // A lane or mapping on a Level may change.
    void get().fetchArrangement();
    void get().fetchMidiMappings();
  },

  renameMixerInput: async (nodeId, portId, name) => {
    set((s) => ({
      nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
        ...d,
        ports: renamePorts(
          d.ports,
          (p) => p.id === portId && p.kind === "audio" && p.direction === "in",
          () => name
        ),
      })),
    }));
    await bridge.renameMixerInput(nodeId, portId, name);
    await get().syncState();
  },

  // Track changes alter ports. Apply the NodePatch.
  addAudioLoopTrack: async (nodeId) => {
    const patch = await bridge.addAudioLoopTrack(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another track (32 is the maximum)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  removeAudioLoopTrack: async (nodeId, portId) => {
    const patch = await bridge.removeAudioLoopTrack(nodeId, portId);
    if (!patch) {
      set({ lastError: "Could not remove that track (an Audio Loop keeps at least one)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    void get().fetchArrangement();
  },

  // Always resends the whole arrangement.
  setAudioLoopTracks: async (nodeId, tracks, loopLengthBeats) => {
    if (refuseFrozen(set, get, nodeId)) return;
    const clampedLength = Math.max(0.0625, loopLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId
          ? n
          : { ...n, data: { ...n.data, audioLoopTracks: tracks, audioLoopLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setAudioLoopTracks(nodeId, tracks, clampedLength);
    // Ports never change here.
    await get().syncState();
  },

  setTunnelChannel: async (nodeId, channel) => {
    const ok = await bridge.setTunnelChannel(nodeId, channel);
    await get().refresh();
    return ok;
  },

  renameTunnelChannel: async (nodeId, name) => {
    const ok = await bridge.renameTunnelChannel(nodeId, name);
    await get().refresh();
    return ok;
  },

  setTunnelKind: async (nodeId, kind) => {
    const ok = await bridge.setTunnelKind(nodeId, kind);
    await get().refresh();
    return ok;
  },

  setNoteText: async (nodeId, text) => {
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, noteText: text } })),
    }));
    await bridge.setNoteText(nodeId, text);
    // Ports never change here.
    await get().syncState();
  },

  setNoteStyle: async (nodeId, fontSize, color) => {
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, noteFontSize: fontSize, noteColor: color } }
      ),
    }));
    await bridge.setNoteStyle(nodeId, fontSize, color);
    await get().syncState();
  },

  setNoteSize: async (nodeId, width, height) => {
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, noteWidth: width, noteHeight: height } }
      ),
    }));
    await bridge.setNoteSize(nodeId, width, height);
    await get().syncState();
  },

  setMeterSize: async (nodeId, width, height) => {
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, meterWidth: width, meterHeight: height } }
      ),
    }));
    await bridge.setMeterSize(nodeId, width, height);
    await get().syncState();
  },

  setPianoRollSize: async (nodeId, width, height) => {
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, pianoRollWidth: width, pianoRollHeight: height } }
      ),
    }));
    await bridge.setPianoRollSize(nodeId, width, height);
    await get().syncState();
  },

  // Scrolling adds no undo step: skip syncState().
  setPianoRollScroll: async (nodeId, x, y) => {
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    if (!node || (node.data.pianoRollScrollX === x && node.data.pianoRollScrollY === y)) return;
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, pianoRollScrollX: x, pianoRollScrollY: y } }
      ),
    }));
    await bridge.setPianoRollScroll(nodeId, x, y);
  },

  // View state only: skip syncState().
  setEditorView: async (nodeId, view) => {
    const node = get().nodes.find((n) => Number(n.id) === nodeId);
    if (!node || (node.data.editorView ?? "") === view) return;
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, editorView: view } })),
    }));
    await bridge.setEditorView(nodeId, view);
  },

  setPianoInputDevice: async (nodeId, identifier) => {
    const result = await bridge.setPianoInputDevice(nodeId, identifier);
    // The backend resolves the name. Failures change nothing.
    if (result.ok) {
      const deviceName = get().midiDeviceOptions?.devices.find((d) => d.identifier === identifier)?.name ?? "";
      set((s) => ({
        nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
          ...d,
          midiInputDeviceId: identifier,
          midiInputDeviceName: deviceName,
        })),
      }));
      await get().syncState();
    }
    return result;
  },

  setMidiOutputDevice: async (nodeId, identifier) => {
    const result = await bridge.setMidiOutputDevice(nodeId, identifier);
    // Same as setPianoInputDevice.
    if (result.ok) {
      const deviceName =
        get().midiDeviceOptions?.outputDevices?.find((d) => d.identifier === identifier)?.name ?? "";
      set((s) => ({
        nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({
          ...d,
          midiOutputDeviceId: identifier,
          midiOutputDeviceName: deviceName,
        })),
      }));
      await get().syncState();
    }
    return result;
  },
});
