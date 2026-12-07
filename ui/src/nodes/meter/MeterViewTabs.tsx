/**
 * Meter view chips. Narrow nodes swap them for a select.
 * See .meter-node__view-tabs in nodes.css.
 * Order mirrors kMeterViewParamId and MeterProcessor::View. Hand-synced.
 */
import { Select } from "@/lib/Select";
import { ChoiceChips } from "@/lib/ChoiceChips";

export const METER_VIEWS = ["Level", "Spectrum", "Loudness", "Stereo", "Scope"] as const;
export type MeterView = (typeof METER_VIEWS)[number];

const VIEW_OPTIONS = METER_VIEWS.map((view, i) => ({ value: i, label: view }));

export function meterViewFromIndex(index: number): MeterView {
  return METER_VIEWS[Math.round(index)] ?? METER_VIEWS[0];
}

export function MeterViewTabs({ activeView, onSelect }: { activeView: number; onSelect: (index: number) => void }) {
  const activeIndex = Math.round(activeView);

  return (
    <div className="meter-node__view-bar">
      <ChoiceChips
        options={VIEW_OPTIONS}
        value={activeIndex}
        onChange={onSelect}
        look="segment-fill"
        className="meter-node__view-tabs"
        label="View"
      />
      <Select
        className="select--compact meter-node__view-select"
        value={activeIndex}
        options={VIEW_OPTIONS}
        onChange={onSelect}
      />
    </div>
  );
}
