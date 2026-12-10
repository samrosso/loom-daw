/**
 * Dock tab holding the open node's advanced editor.
 * store.openEditor names one at a time.
 * Keyed `${kind}:${nodeId}`, so switching remounts cleanly.
 * Tools go in the dock header.
 */
import { useGraphStore } from "@/store";
import { PianoRollEditorPanel } from "@/nodes/PianoRollEditor";
import { AudioLoopEditorPanel } from "@/nodes/AudioLoopEditor";
import { CurveLfoEditorPanel } from "@/nodes/CurveLfoEditor";
import { OscillatorWaveformEditorPanel } from "@/nodes/OscillatorWaveformEditor";
import { SaturationCurveEditorPanel } from "@/nodes/SaturationCurveEditor";
import { SequencerEditorPanel } from "@/nodes/SequencerEditor";
import { isTextEntry } from "@/lib/textEntry";

// Unhandled delete keys would remove the edited node.
function keepDeleteKeys(e: React.KeyboardEvent) {
  if (isTextEntry(e.target)) return;
  const key = e.key.toLowerCase();
  if (key === "delete" || key === "backspace" || key === "x") e.stopPropagation();
}

export function EditorPane() {
  const openEditor = useGraphStore((s) => s.openEditor);
  if (!openEditor) return null;
  const { kind, nodeId } = openEditor;

  return (
    <div className={`editor-panel editor-panel--${kind}`} onKeyDown={keepDeleteKeys}>
      {kind === "pianoroll" && <PianoRollEditorPanel nodeId={nodeId} />}
      {kind === "audioLoop" && <AudioLoopEditorPanel nodeId={nodeId} />}
      {kind === "curveLfo" && <CurveLfoEditorPanel nodeId={nodeId} />}
      {kind === "oscillator" && <OscillatorWaveformEditorPanel nodeId={nodeId} />}
      {kind === "saturation" && <SaturationCurveEditorPanel nodeId={nodeId} />}
      {kind === "sequencer" && <SequencerEditorPanel nodeId={nodeId} />}
    </div>
  );
}
