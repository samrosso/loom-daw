/**
 * Draws open automation takes live, in red.
 * Includes provisional rows for knobs without a lane.
 *
 * Points come from liveStore recordingTakes, drawn imperatively.
 * A held latch draws flat to the playhead, as committed.
 */
import { useEffect, useRef } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { laneDefaultHeight } from "@/arrangement/arrangementMath";

const SWITCH_STOP_PORT = 0xffff;   // switchStopPortId, GraphTypes.h

export function RecordingTakeOverlay({
  laneKey,
  pxPerBeat,
  height,
}: {
  laneKey: string;
  pxPerBeat: number;
  height: number;
}) {
  const pathRef = useRef<SVGPathElement>(null);
  const lineRef = useRef<SVGPathElement>(null);

  const redraw = useLiveFrame(
    [
      { channel: "recordingTakes", key: laneKey },
      { channel: "transport", key: "ppqPosition" },
    ],
    () => {
      const fill = pathRef.current;
      const line = lineRef.current;
      if (!fill || !line) return;

      const take = liveStore.get("recordingTakes", laneKey);
      if (take === undefined) {
        fill.setAttribute("d", "");
        line.setAttribute("d", "");
        return;
      }

      const now = Math.max(take.start, liveStore.get("transport", "ppqPosition") ?? take.start);
      const x = (beats: number) => (beats * pxPerBeat).toFixed(1);

      if (take.kind === "automation") {
        const y = (v: number) => ((1 - Math.min(1, Math.max(0, v))) * height).toFixed(1);
        let d = "";
        let lastY = "";
        for (const [beats, value] of take.points) {
          lastY = y(value);
          d += `${d === "" ? "M" : "L"}${x(beats)} ${lastY}`;
        }
        if (d === "") {
          fill.setAttribute("d", "");
          line.setAttribute("d", "");
          return;
        }
        d += `L${x(now)} ${lastY}`;   // the hold to the playhead
        line.setAttribute("d", d);
        const first = take.points[0][0];
        fill.setAttribute("d", `${d}L${x(now)} ${height}L${x(first)} ${height}Z`);
        return;
      }

      // Switch take: Off or Stop leaves a gap.
      let d = "";
      const changes = take.changes;
      for (let i = 0; i < changes.length; i++) {
        const [from, port] = changes[i];
        const to = i + 1 < changes.length ? changes[i + 1][0] : now;
        if (port === 0 || port === SWITCH_STOP_PORT || to <= from) continue;
        d += `M${x(from)} 0H${x(to)}V${height}H${x(from)}Z`;
      }
      fill.setAttribute("d", d);
      line.setAttribute("d", "");
    }
  );

  useEffect(() => redraw(), [pxPerBeat, height, redraw]);

  return (
    <svg className="arrangement-rec-take" aria-hidden="true">
      <path ref={pathRef} className="arrangement-rec-take__fill" />
      <path ref={lineRef} className="arrangement-rec-take__line" />
    </svg>
  );
}

/** Row for a take with no lane yet. */
export function ProvisionalLaneRow({
  laneKey,
  kind,
  label,
  detail,
  pxPerBeat,
}: {
  laneKey: string;
  kind: "automation" | "switch";
  label: string;
  detail: string;
  pxPerBeat: number;
}) {
  const height = laneDefaultHeight({ kind });
  return (
    <div
      className={`arrangement-timeline__row arrangement-lane arrangement-lane--provisional ${
        kind === "automation" ? "arrangement-lane--automation" : ""
      }`}
      style={{ height }}
    >
      <div className="arrangement-timeline__label arrangement-lane__label" title={`${label}: recording, the lane is created on commit`}>
        <span className="arrangement-lane__name">
          {label}
          {detail && <span className="arrangement-lane__param">{detail}</span>}
        </span>
        <span className="arrangement-lane__rec chip-button">REC</span>
      </div>
      <div className="arrangement-lane__cells">
        <RecordingTakeOverlay laneKey={laneKey} pxPerBeat={pxPerBeat} height={Math.max(1, height - 8)} />
      </div>
    </div>
  );
}
