/**
 * OscillatorWaveformEditor — the Oscillator's "Edit" button's canvas editor for
 * an Oscillator node's "Custom" waveform choice (OscillatorNode.tsx opens it
 * in EditorPanel.tsx's docked bottom panel).
 *
 * The canvas and its four gestures are the shared CurvePointCanvas.tsx (see
 * its header for the gestures and why CurveLfoEditor.tsx keeps its own).
 * What is left here is the Oscillator's part: it reads data.oscillatorWaveform,
 * commits through setOscillatorWaveform, and draws a periodic cycle (the last
 * point bends back to the first). No playhead: an Oscillator has no per-cycle
 * phase push event.
 *
 * All edits go through setOscillatorWaveform (ui/src/store.ts), which
 * optimistically patches the store before the bridge round trip lands and
 * commits once, on pointerup — one undo step per gesture, matching
 * CurveLfoEditor's own contract.
 */
import { useState } from "react";
import { useGraphStore } from "@/store";
import { CurvePointCanvas } from "@/nodes/CurvePointCanvas";
import { PORT_COLORS } from "@/lib/portColors";
import type { CurveLfoPoint } from "@/types";
import { Select } from "@/lib/Select";
import { DockHeader, DockFieldLabel } from "@/dock/dockSlots";

// Matches Source/Nodes/OscillatorProcessor.cpp's defaultWaveformCurve()
// exactly — a bipolar, DC-free triangle — so a Custom oscillator that has
// never round-tripped through the backend still renders a sane shape.
export const DEFAULT_OSC_WAVEFORM: CurveLfoPoint[] = [
  { x: 0, y: 0, curve: 0 },
  { x: 0.25, y: 1, curve: 0 },
  { x: 0.5, y: 0, curve: 0 },
  { x: 0.75, y: -1, curve: 0 },
];

export const GRID_DIVISION_OPTIONS = [2, 4, 8, 16, 32];
const DEFAULT_GRID_DIVISIONS = 4;

export function OscillatorWaveformEditorPanel({ nodeId }: { nodeId: number }) {
  const node = useGraphStore((s) => s.nodes.find((n) => Number(n.id) === nodeId));
  const setOscillatorWaveform = useGraphStore((s) => s.setOscillatorWaveform);
  const points =
    node?.data.oscillatorWaveform && node.data.oscillatorWaveform.length > 0
      ? node.data.oscillatorWaveform
      : DEFAULT_OSC_WAVEFORM;

  const [gridDivisions, setGridDivisions] = useState(DEFAULT_GRID_DIVISIONS);

  return (
    <div className="curve-lfo-editor">
      <DockHeader
        meta={
          <span>
            {points.length} {points.length === 1 ? "point" : "points"}
          </span>
        }
        tools={
          <>
            <DockFieldLabel>Grid</DockFieldLabel>
            <Select
              className="curve-lfo-editor__grid-select"
              options={GRID_DIVISION_OPTIONS.map((n) => ({ value: n, label: String(n) }))}
              value={gridDivisions}
              onChange={setGridDivisions}
            />
          </>
        }
      />

      <div className="curve-lfo-editor__canvas-wrap">
        <CurvePointCanvas
          points={points}
          onCommit={(next) => void setOscillatorWaveform(nodeId, next)}
          wrap
          gridDivisions={gridDivisions}
          color={PORT_COLORS.audio}
        />
      </div>
    </div>
  );
}
