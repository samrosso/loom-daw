/**
 * The Meter node's view tabs: Level, Spectrum, Loudness, Stereo, Scope, as a
 * row of text chips under the ports (the shared .param-chips group: a choice
 * inside a node is a chip group, not a panel tab). When the node is too
 * narrow for all five labels, a container query swaps the row for one select
 * (see .meter-node__view-tabs in nodes.css), so a label is never cut.
 *
 * Order mirrors Source/Graph/GraphTypes.h's kMeterViewParamId stepped
 * indices (0..4) and MeterProcessor::View exactly. Hand-synced, same caveat
 * every other backend/frontend id pair in this codebase carries (AGENTS.md
 * gotcha #8). Seven views until the 2026-12 update: Spectrogram is now
 * Spectrum's Sono shape, Correlation and Gonio the Stereo view.
 */
import { Select } from "@/lib/Select";
import { chipButtonClass } from "@/lib/buttonStyles";

export const METER_VIEWS = ["Level", "Spectrum", "Loudness", "Stereo", "Scope"] as const;
export type MeterView = (typeof METER_VIEWS)[number];

export function meterViewFromIndex(index: number): MeterView {
  return METER_VIEWS[Math.round(index)] ?? METER_VIEWS[0];
}

export function MeterViewTabs({ activeView, onSelect }: { activeView: number; onSelect: (index: number) => void }) {
  const activeIndex = Math.round(activeView);

  return (
    <div className="meter-node__view-bar">
      <div className="param-chips meter-node__view-tabs">
        {METER_VIEWS.map((view, index) => (
          <button
            key={view}
            type="button"
            aria-pressed={index === activeIndex}
            className={chipButtonClass(index === activeIndex ? "selected" : "neutral")}
            onClick={() => onSelect(index)}
          >
            {view}
          </button>
        ))}
      </div>
      <Select
        className="select--compact meter-node__view-select"
        value={activeIndex}
        options={METER_VIEWS.map((view, i) => ({ value: i, label: view }))}
        onChange={onSelect}
      />
    </div>
  );
}
