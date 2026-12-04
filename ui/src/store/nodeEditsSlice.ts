// Kind-specific node edits: patterns, switches, curves, dynamic inputs,
// tunnels, MIDI devices and Note/Meter/Piano Roll display state.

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
  // Macro node — see bridge.ts's matching calls. knobIndex is 1-based;
  // removeMacroKnob renumbers the knobs above the one it removes.
  addMacroKnob: (nodeId: number) => Promise<void>;
  // Math node: grow/shrink the highest input, applying the backend NodePatch.
  addMathInput: (nodeId: number) => Promise<void>;
  removeMathInput: (nodeId: number) => Promise<void>;
  // MIDI Splitter: grow, or remove one output and renumber the rest.
  addMidiSplitterOutput: (nodeId: number) => Promise<void>;
  removeMidiSplitterOutput: (nodeId: number, portId: number) => Promise<void>;
  removeMacroKnob: (nodeId: number, knobIndex: number) => Promise<void>;
  renameMacroKnob: (nodeId: number, knobIndex: number, name: string) => Promise<void>;
  renameMacroNode: (nodeId: number, name: string) => Promise<void>;

  // Button Macro node — see bridge.ts's matching calls. buttonId is
  // permanent for its own lifetime (unlike knobIndex above, removing a
  // button never renumbers a survivor). Node-level rename reuses the
  // generic renameNode above, no bespoke renameButtonMacroNode.
  addButtonMacroButton: (nodeId: number) => Promise<void>;
  removeButtonMacroButton: (nodeId: number, buttonId: number) => Promise<void>;
  renameButtonMacroButton: (nodeId: number, buttonId: number, name: string) => Promise<void>;
  // Live-audio-only, no undo, no refresh() — see queueMidiSwitchInput's own
  // comment for the identical "transient live state, not authored content"
  // contract this follows.
  pressButtonMacroButton: (nodeId: number, buttonId: number, down: boolean) => Promise<void>;

  // M10
  setPianoRollNotes: (nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number) => Promise<void>;
  // Piano Roll v2 lanes. Optimistic, then the backend's patch (mod lanes add ports).
  setPianoRollLanes: (nodeId: number, lanes: PianoRollLane[]) => Promise<void>;
  importPianoRollMidi: (nodeId: number, path?: string) => Promise<void>;
  exportPianoRollMidi: (nodeId: number) => Promise<void>;
  setSequencerSteps: (nodeId: number, notes: MidiNoteDescriptor[], patternLengthBeats: number) => Promise<void>;
  setSequencerRate: (nodeId: number, rateIndex: number) => Promise<void>;
  // Drum Pattern: the Sequencer's two pattern actions for the 16-lane grid.
  // setDrumPatternSteps resolves false when the backend refuses the hits.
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
  // Saturation's Custom transfer curve, see bridge.setSaturationCurve.
  setSaturationCurve: (nodeId: number, points: CurveLfoPoint[]) => Promise<void>;
  queueMidiSwitchInput: (nodeId: number, inputPort: number) => Promise<void>;
  // Explicit +/- input buttons — see bridge.ts's own doc comments.
  // removeMidiSwitchInput can renumber survivors' DISPLAY NAMES.
  addMidiSwitchInput: (nodeId: number) => Promise<void>;
  removeMidiSwitchInput: (nodeId: number, portId: number) => Promise<void>;
  // AudioSwitch's exact analogues of the five MidiSwitch actions above —
  // see bridge.ts's own doc comments.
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
  // MIDI/Audio Clips: renames one input. Empty restores the default name.
  renameSwitchInput: (nodeId: number, portId: number, name: string) => Promise<void>;
  // Explicit +/- input buttons for the Mixer — see bridge.ts's own doc
  // comments. removeMixerInput can renumber survivors' IDS (port, Level,
  // Mute alike), not just display names — a bigger remap than MidiSwitch's
  // own removal above.
  addMixerInput: (nodeId: number) => Promise<void>;
  removeMixerInput: (nodeId: number, portId: number) => Promise<void>;
  renameMixerInput: (nodeId: number, portId: number, name: string) => Promise<void>;
  // Explicit +/- track buttons for AudioLoop — see bridge.ts's own doc
  // comments. removeAudioLoopTrack can renumber survivors' port ids/names,
  // same "array position, not the port's own id" reasoning as
  // removeMixerInput above.
  addAudioLoopTrack: (nodeId: number) => Promise<void>;
  removeAudioLoopTrack: (nodeId: number, portId: number) => Promise<void>;
  // Overlay editor (AudioLoopEditor.tsx): replaces a node's whole track/clip
  // arrangement — same "always resend the whole thing" shape
  // setPianoRollNotes above uses.
  setAudioLoopTracks: (nodeId: number, tracks: AudioLoopTrackDescriptor[], loopLengthBeats: number) => Promise<void>;

  // Note node: see NoteNode.tsx's own header comment for the full "three
  // independent commit granularities" rationale. All three patch this
  // node's local data optimistically before their bridge call, then
  // syncState() rather than refresh(); none adds, removes, or renames a
  // port, so a full getGraphState() refetch would be pure cost, same
  // reasoning setPianoRollNotes/setAudioLoopTracks above already establish.
  setNoteText: (nodeId: number, text: string) => Promise<void>;
  // Tunnel In/Out. Each resolves to the backend's ok, false when refused
  // (a cycle, a name already in use), then refreshes: a retype changes
  // ports and can drop cables across the whole channel.
  setTunnelChannel: (nodeId: number, channel: string) => Promise<boolean>;
  renameTunnelChannel: (nodeId: number, name: string) => Promise<boolean>;
  setTunnelKind: (nodeId: number, kind: PortKind) => Promise<boolean>;
  setNoteStyle: (nodeId: number, fontSize: number, color: string) => Promise<void>;
  setNoteSize: (nodeId: number, width: number, height: number) => Promise<void>;

  setMeterSize: (nodeId: number, width: number, height: number) => Promise<void>;
  setPianoRollSize: (nodeId: number, width: number, height: number) => Promise<void>;
  setPianoRollScroll: (nodeId: number, x: number, y: number) => Promise<void>;
  // Any kind: the editor panel's view-state JSON, see types.ts editorView.
  setEditorView: (nodeId: number, view: string) => Promise<void>;

  // PianoInput: picks the hardware MIDI input device a Piano Input node
  // forwards ("" = None). Refetches graph state on success, same refetch
  // shape loadSample uses; returns the { ok, error? } result so
  // PianoInputNode.tsx can show its own inline error line (mirrors
  // Settings.tsx's MidiTab).
  setPianoInputDevice: (
    nodeId: number,
    identifier: string,
  ) => Promise<{ ok: boolean; error?: string }>;
  // MidiOutput: the same, for a MIDI Output node's output device.
  setMidiOutputDevice: (
    nodeId: number,
    identifier: string,
  ) => Promise<{ ok: boolean; error?: string; superseded?: boolean }>;
}

export const createNodeEditsSlice = (set: StoreSet, get: StoreGet): NodeEditsSlice => ({
  // Macro node. Add and remove change real ports/params (a removal also
  // renumbers the surviving knobs' ids and drops the wires that orphans),
  // which the frontend can't predict from its own optimistic patch. Both
  // apply the backend's NodePatch for this one node instead.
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
    // Later outputs' params renumber, so their automation lanes may move.
    void get().fetchArrangement();
  },

  removeMathInput: async (nodeId) => {
    const patch = await bridge.removeMathInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not remove that input (a Math node keeps at least two)." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // An automation lane on the removed input's knob may have changed.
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
    // An automation lane on a removed or renumbered knob may have changed.
    void get().fetchArrangement();
  },

  // Renames are the exception to the comment above: nothing is added,
  // removed or renumbered, so an optimistic patch is exact. Port and param
  // ids both equal knobIndex (MacroProcessor::portIdForKnob/paramIdForKnob).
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

  // Button Macro node. Same NodePatch shape as the Macro knob actions above.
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

  // Rename is exact to patch locally, same exception renameMacroKnob takes.
  // Port ids mirror ButtonMacroButtonProcessor::controlOutPortId (2n-1) and
  // midiOutPortId (2n); the MIDI port keeps its " (MIDI)" suffix.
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
    // No optimistic patch and no refresh() — transient live performance
    // state, not authored project content, same contract queueMidiSwitchInput
    // below already follows.
    await bridge.pressButtonMacroButton(nodeId, buttonId, down);
  },

  setPianoRollNotes: async (nodeId, rawNotes, patternLengthBeats) => {
    // Every note leaves with an id, the same one the backend would give it.
    const notes = withNoteIds(rawNotes);
    // Optimistic local patch first — instant grid feedback on every note
    // click instead of waiting a full bridge round trip + getGraphState()
    // refetch before anything visibly changes (GraphModel::
    // setPianoRollPattern clamps patternLengthBeats the same way, so this
    // matches what the follow-up refresh() below will confirm). The
    // refresh still runs, just after the UI has already updated — it's
    // what keeps canUndo/canRedo and any other node's derived state
    // (untouched here) authoritative.
    const clampedLength = Math.max(0.0625, patternLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setPianoRollNotes(nodeId, notes, clampedLength);
    // syncState(), not refresh() — the optimistic patch above already is
    // this node's full new state; see "Stop refetching the whole graph per
    // edit" in setParamValue's own comment for the general rationale (this
    // is the exact case that motivated it — a single note click on a large
    // graph was triggering a full getGraphState() round trip).
    await get().syncState();
  },

  setPianoRollLanes: async (nodeId, lanes) => {
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, pianoRollLanes: lanes } })),
    }));
    const patch = await bridge.setPianoRollLanes(nodeId, lanes);
    if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    await get().syncState();
  },

  importPianoRollMidi: async (nodeId, path) => {    // No optimistic patch here, unlike setPianoRollNotes above — the actual
    // parsed notes only exist backend-side (MidiFileIO::readPatternFromMidiFile
    // runs in ProjectController::importPianoRollMidi), so the backend returns
    // this node's fresh descriptor (NodePatch), same as loadSample's own shape.
    // `path` set: a dropped file, no dialog.
    const patch = path ? await bridge.importPianoRollMidi(nodeId, path) : await bridge.importPianoRollMidi(nodeId);
    if (!patch) {
      set({ lastError: "Failed to import the MIDI file — cancelled, unreadable, or no notes found." });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  exportPianoRollMidi: async (nodeId) => {
    // No graph state changes on export, so no refresh() — just surface a
    // failure (dialog cancelled, or the destination couldn't be written).
    const ok = await bridge.exportPianoRollMidi(nodeId);
    if (!ok) {
      set({ lastError: "Failed to export the MIDI file — cancelled, or the destination couldn't be written." });
    }
  },

  setSequencerSteps: async (nodeId, notes, patternLengthBeats) => {
    // Same optimistic-patch-then-refresh shape as setPianoRollNotes above.
    const clampedLength = Math.max(0.0625, patternLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setSequencerSteps(nodeId, notes, clampedLength);
    // syncState(), not refresh() — same rationale as setPianoRollNotes above.
    await get().syncState();
  },

  setSequencerRate: async (nodeId, rateIndex) => {
    // Optimistic patch mirrors the rescale ProjectController::
    // setSequencerRate performs authoritatively server-side (see that
    // method's own comment) — same notes/patternLengthBeats/param-value
    // shape setSequencerSteps/setParamValueLive already patch, just all
    // three together so the step grid never flashes an inconsistent
    // in-between frame.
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
    // syncState(), not refresh() — same rationale as setSequencerSteps above.
    await get().syncState();
  },

  setDrumPatternSteps: async (nodeId, notes, patternLengthBeats) => {
    // Optimistic, setSequencerSteps' shape. A refusal leaves the backend
    // untouched, and the syncState() below puts the old hits back.
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, notes, patternLengthBeats } }
      ),
    }));
    const ok = await bridge.setDrumPatternSteps(nodeId, notes, patternLengthBeats);
    if (!ok) {
      // Refused: fetch the node back so the optimistic hits disappear.
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    }
    await get().syncState();
    return ok;
  },

  setDrumPatternRate: async (nodeId, rateIndex) => {
    // The backend rescales the hits with the Rate (setSequencerRate's
    // contract), so the node comes back whole rather than patched here.
    const changed = await bridge.setDrumPatternRate(nodeId, rateIndex);
    if (changed) {
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
    }
    await get().syncState();
  },

  setMidiSwitchState: async (nodeId, mode, gridNumerator, gridDenominator, rotation, weights) => {
    // Same optimistic-patch-then-refresh shape as setSequencerSteps above —
    // mode/grid aren't patched here (they ride the generic setParam path,
    // whose own optimistic patch already covers them), only the structured
    // fields this call actually owns.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, rotation, weights } })),
    }));
    await bridge.setMidiSwitchState(nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    // syncState(), not refresh() — same rationale as setPianoRollNotes above.
    await get().syncState();
  },

  setCurveLfoPoints: async (nodeId, points) => {
    // Same optimistic-patch-then-refresh shape as setPianoRollNotes above.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, curvePoints: points } })),
    }));
    await bridge.setCurveLfoPoints(nodeId, points);
    // syncState(), not refresh() — same rationale as setPianoRollNotes above.
    await get().syncState();
  },

  setOscillatorWaveform: async (nodeId, points) => {
    // Same optimistic-patch-then-syncState shape as setCurveLfoPoints above —
    // no port change, so a full refresh() isn't needed.
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, oscillatorWaveform: points } },
      ),
    }));
    await bridge.setOscillatorWaveform(nodeId, points);
    await get().syncState();
  },

  setSaturationCurve: async (nodeId, points) => {
    // Same optimistic-patch-then-syncState shape as setCurveLfoPoints. The
    // backend pins the end points and may refuse; syncState brings back
    // whatever it actually kept.
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, curvePoints: points } })),
    }));
    await bridge.setSaturationCurve(nodeId, points);
    await get().syncState();
  },

  queueMidiSwitchInput: async (nodeId, inputPort) => {
    // No optimistic patch and no refresh() — this is transient live
    // scheduling state (mirrors previewParam's contract), not authored
    // project content; midiSwitchState's own push-event slice picks up the
    // queued/active change on its next ~30Hz tick instead.
    await bridge.queueMidiSwitchInput(nodeId, inputPort);
  },

  // Explicit +/- input buttons. Each adds or removes a real port (and, for
  // a removal, drops an edge and can rename the surviving inputs' display
  // names), none of which the frontend can safely predict on its own. The
  // backend returns the node's fresh descriptor instead (NodePatch), so
  // only this node is swapped in. A full refresh() here froze the UI for
  // seconds on a heavy project.
  addMidiSwitchInput: async (nodeId) => {
    const patch = await bridge.addMidiSwitchInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another MIDI Clips input (8 is the maximum)." });
      return;
    }
    // Patch this one node, not a full refresh(): see applyNodePatch.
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
    // Patch this one node, not a full refresh(): see applyNodePatch.
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
    // An arrangement Input clip on the removed port fell back to Auto.
    void get().fetchArrangement();
  },

  // AudioSwitch's exact analogues of the four MidiSwitch actions above —
  // same optimistic-patch-then-syncState/no-patch-transient/node-patch
  // split, same rationale.
  setAudioSwitchState: async (nodeId, mode, gridNumerator, gridDenominator, rotation, weights) => {
    set((s) => ({
      nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, rotation, weights } })),
    }));
    await bridge.setAudioSwitchState(nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    await get().syncState();
  },

  queueAudioSwitchInput: async (nodeId, inputPort) => {
    // No optimistic patch and no refresh() — transient live scheduling
    // state, same contract as queueMidiSwitchInput above.
    await bridge.queueAudioSwitchInput(nodeId, inputPort);
  },

  addAudioSwitchInput: async (nodeId) => {
    const patch = await bridge.addAudioSwitchInput(nodeId);
    if (!patch) {
      set({ lastError: "Could not add another Audio Clips input (8 is the maximum)." });
      return;
    }
    // Patch this one node, not a full refresh(): see applyNodePatch.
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
    // Patch this one node, not a full refresh(): see applyNodePatch.
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
    // An arrangement Input clip on the removed port fell back to Auto.
    void get().fetchArrangement();
  },

  // No optimistic patch: an empty name resolves to a default server-side,
  // so the backend's NodePatch carries the resolved name back.
  renameSwitchInput: async (nodeId, portId, name) => {
    const patch = await bridge.renameSwitchInput(nodeId, portId, name);
    if (!patch) {
      set({ lastError: "Could not rename that input." });
      return;
    }
    // Patch this one node, not a full refresh(): see applyNodePatch.
    set((s) => ({
      ...applyNodePatch(patch, s.nodes, s.edges),
      canUndo: patch.canUndo,
      canRedo: patch.canRedo,
      tempo: patch.tempo,
      isPlaying: patch.isPlaying,
      lastError: null,
    }));
  },

  // Same shape/rationale as addMidiSwitchInput/removeMidiSwitchInput above
  // — the full refresh() is required here even more than for MidiSwitch,
  // since a Mixer removal can renumber every surviving input's actual ids
  // (port, Level, Mute), not just cosmetic display names.
  // Both apply the backend's NodePatch. A removal's renumbering re-points
  // surviving wires in place; the patch's `edges` carry those back.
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
    // An automation lane on a removed or renumbered Level may have changed.
    void get().fetchArrangement();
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

  // Same shape/rationale as addMixerInput/removeMixerInput above — the full
  // refresh() is required since a track add/remove changes the node's own
  // port list (a new/removed "Track N Out" handle on the canvas), not just
  // its data content the way setAudioLoopTracks below does.
  // Both apply the backend's NodePatch, same as the Mixer.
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

  // Same optimistic-patch-then-refresh shape as setPianoRollNotes above —
  // used for every add/remove/move/trim/delete/length-change clip edit
  // alike, always resending the node's whole track/clip arrangement.
  setAudioLoopTracks: async (nodeId, tracks, loopLengthBeats) => {
    const clampedLength = Math.max(0.0625, loopLengthBeats);
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) !== nodeId
          ? n
          : { ...n, data: { ...n.data, audioLoopTracks: tracks, audioLoopLengthBeats: clampedLength } }
      ),
    }));
    await bridge.setAudioLoopTracks(nodeId, tracks, clampedLength);
    // syncState(), not refresh() — same rationale as setPianoRollNotes
    // above: this never changes the node's own port list, only its data.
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
    // syncState(), not refresh(): same rationale as setPianoRollNotes
    // above. A text edit never touches this node's own port list.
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

  // No syncState(): a scroll adds no undo step, so nothing it mirrors moved.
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

  // No syncState(), same reason as setPianoRollScroll: view state only.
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
    // Patched locally on success, then syncState(), not refresh(). The
    // backend resolves the display name from the same device catalogue
    // midiDeviceOptions lists (MidiControllerHub::getAvailableDevices),
    // empty for "None" or an id not in it. On failure the descriptor is
    // untouched server-side, so nothing to patch; the caller shows the
    // error inline.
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
    // Same local patch then syncState() as setPianoInputDevice.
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
