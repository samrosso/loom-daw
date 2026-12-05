/**
 * Ruler marks and time grid. Audio Loop editor shares them.
 * The caller owns .arrangement-ruler and its gestures.
 */
import { beatOfBar, clockStepSeconds, formatClock, meterSegments, type MeterSource, type TempoMap } from "@/arrangement/arrangementMath";
import { arrangementGridStyle } from "@/arrangement/gridStyle";

// Labels and minor ticks thin out when zoomed far out.
// The shortest bar sets spacing, so nothing crowds.
export function RulerTicks({
  meter,
  tempoMap,
  pxPerBeat,
  contentBeats,
}: {
  meter: MeterSource;
  tempoMap: TempoMap;
  pxPerBeat: number;
  contentBeats: number;
}) {
  const barPx = Math.min(...meterSegments(meter).map((m) => m.beats)) * pxPerBeat;
  let labelEvery = 1;
  while (labelEvery * barPx < 28) labelEvery *= 2;
  let tickEvery = 1;
  while (tickEvery * barPx < 4) tickEvery *= 2;
  const ticks = [];
  for (let bar = 0; ; bar += tickEvery) {
    const at = beatOfBar(meter, bar);
    if (at >= contentBeats) break;
    ticks.push(
      <div
        key={bar}
        className={`arrangement-ruler__tick ${bar % labelEvery === 0 ? "arrangement-ruler__tick--major" : ""}`}
        style={{ left: at * pxPerBeat }}
      >
        {bar % labelEvery === 0 && <span className="arrangement-ruler__label">{bar + 1}</span>}
      </div>
    );
  }

  // The clock step uses the slowest tempo: labels sit closest.
  const clockStep = clockStepSeconds(pxPerBeat, tempoMap.minBpm, 44);
  const contentSeconds = tempoMap.secondsAt(contentBeats);
  for (let i = 0; clockStep > 0 && i * clockStep <= contentSeconds; i++) {
    const seconds = i * clockStep;
    ticks.push(
      <div key={`t${i}`} className="arrangement-ruler__clock-tick" style={{ left: tempoMap.beatAt(seconds) * pxPerBeat }}>
        <span className="arrangement-ruler__clock-label">{formatClock(seconds, clockStep < 1)}</span>
      </div>
    );
  }
  return <>{ticks}</>;
}

// Keep first in the DOM. Every lane paints over it.
// One layer per run of equal bars.
// `left` is the label column's width.
export function TimeGrid({
  meter,
  pxPerBeat,
  contentBeats,
  left,
}: {
  meter: MeterSource;
  pxPerBeat: number;
  contentBeats: number;
  left: number;
}) {
  return (
    <>
      {meterSegments(meter)
        .filter((run) => run.start < contentBeats)
        .map((run) => (
          <div
            key={run.startBar}
            className="arrangement-timeline__grid"
            style={{
              left: left + run.start * pxPerBeat,
              width: (Math.min(run.end, contentBeats) - run.start) * pxPerBeat,
              ...arrangementGridStyle(pxPerBeat, run.beats, run.unit),
            }}
          />
        ))}
    </>
  );
}
