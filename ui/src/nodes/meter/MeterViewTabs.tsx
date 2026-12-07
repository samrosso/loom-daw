/**
 * Meter view tabs. Narrow nodes swap them for a select.
 * See .meter-node__view-tabs in nodes.css.
 * Order mirrors kMeterViewParamId and MeterProcessor::View. Hand-synced.
 */
import { Select } from "@/lib/Select";
import { TabStrip } from "@/lib/TabStrip";

export const METER_VIEWS = ["Level", "Spectrum", "Loudness", "Stereo", "Scope"] as const;
export type MeterView = (typeof METER_VIEWS)[number];

const VIEW_OPTIONS = METER_VIEWS.map((view, i) => ({ value: i, label: view }));
const VIEW_TABS = METER_VIEWS.map((view) => ({ id: view, label: view }));

export function meterViewFromIndex(index: number): MeterView {
  return METER_VIEWS[Math.round(index)] ?? METER_VIEWS[0];
}

export function MeterViewTabs({ activeView, onSelect }: { activeView: number; onSelect: (index: number) => void }) {
  const activeIndex = Math.round(activeView);

  return (
    <div className="meter-node__view-bar">
      <TabStrip
        size="node"
        tabs={VIEW_TABS}
        value={meterViewFromIndex(activeIndex)}
        onChange={(view) => onSelect(METER_VIEWS.indexOf(view))}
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
