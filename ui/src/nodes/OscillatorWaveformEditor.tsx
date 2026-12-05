/**
 * Oscillator Custom waveform editor.
 * Canvas and gestures come from CurvePointCanvas.tsx.
 * Draws a periodic cycle, with no playhead.
 * One undo step per gesture.
 */
import { useState } from "react";
import { useGraphStore } from "@/store";
import { CurvePointCanvas } from "@/nodes/CurvePointCanvas";
import { PORT_COLORS } from "@/lib/portColors";
import type { CurveLfoPoint } from "@/types";
import { Select } from "@/lib/Select";
import { DockHeader, DockFieldLabel } from "@/dock/dockSlots";

// Matches defaultWaveformCurve() in OscillatorProcessor.cpp.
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
