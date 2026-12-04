/**
 * EditorPane — the dock tab (dock/BottomDock.tsx) holding the open node's
 * advanced editor: PianoRoll, Sequencer, AudioLoop, CurveLfo, Oscillator's
 * Custom waveform or Saturation's Custom curve. The rest of the app stays
 * usable while it is open.
 *
 * Single slot: store.ts's `openEditor` names at most one node's editor at a
 * time. BottomDock keys this pane by `${kind}:${nodeId}`, so switching which
 * node is edited remounts it cleanly (flushes any in-flight drag in the
 * outgoing editor, resets its local UI state) rather than reusing state
 * across a different node, the same rationale each editor's own
 * dragCleanupRef unmount effect relies on.
 *
 * Every editor fills the pane edge to edge and puts its readouts and tools
 * in the dock header (dockSlots.tsx), so the six read as one family.
 */
import { useGraphStore } from "@/store";
import { PianoRollEditorPanel } from "@/nodes/PianoRollEditor";
import { AudioLoopEditorPanel } from "@/nodes/AudioLoopEditor";
import { CurveLfoEditorPanel } from "@/nodes/CurveLfoEditor";
import { OscillatorWaveformEditorPanel } from "@/nodes/OscillatorWaveformEditor";
import { SaturationCurveEditorPanel } from "@/nodes/SaturationCurveEditor";
import { SequencerEditorPanel } from "@/nodes/SequencerEditor";

export function EditorPane() {
  const openEditor = useGraphStore((s) => s.openEditor);
  if (!openEditor) return null;
  const { kind, nodeId } = openEditor;

  return (
    <div className={`editor-panel editor-panel--${kind}`}>
      {kind === "pianoroll" && <PianoRollEditorPanel nodeId={nodeId} />}
      {kind === "audioLoop" && <AudioLoopEditorPanel nodeId={nodeId} />}
      {kind === "curveLfo" && <CurveLfoEditorPanel nodeId={nodeId} />}
      {kind === "oscillator" && <OscillatorWaveformEditorPanel nodeId={nodeId} />}
      {kind === "saturation" && <SaturationCurveEditorPanel nodeId={nodeId} />}
      {kind === "sequencer" && <SequencerEditorPanel nodeId={nodeId} />}
    </div>
  );
}
