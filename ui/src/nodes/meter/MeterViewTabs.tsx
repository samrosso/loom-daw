/**
 * Meter view chips. Narrow nodes swap them for a select.
 * See .meter-node__view-tabs in nodes.css.
 * Order mirrors kMeterViewParamId and MeterProcessor::View. Hand-synced.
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
