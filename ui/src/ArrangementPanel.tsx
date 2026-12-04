/**
 * ArrangementPane — the dock tab (dock/BottomDock.tsx) holding the song
 * arrangement: one lane of free clips per MidiSwitch/AudioSwitch the user
 * added (canvas right-click "Add to Arrangement"), named markers and a song
 * end. See the removed spec 2026-11-05-arrangement-panel-design (git
 * history).
 *
 * This file puts the playhead readout, song length and the panel tools in
 * the dock header (dockSlots.tsx). The timeline itself lives in
 * ui/src/arrangement/.
 */
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { DockHeader, DockFieldLabel, DockSeparator } from "@/dock/dockSlots";
import { useGraphStore } from "@/store";
import { Select } from "@/lib/Select";
import { chipButtonClass } from "@/lib/buttonStyles";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { ArrangementTimeline } from "@/arrangement/ArrangementTimeline";
import {
  barNumberAt,
  buildTempoMap,
  formatClock,
  formatPosition,
  SNAP_OPTIONS,
  addMarker,
  canAddMarker,
  hasSong,
  setLoopEnabled,
  setSnap,
  snapGrid,
  songLengthBeats,
  tempoPointsInEffect,
} from "@/arrangement/arrangementMath";

export function ArrangementPane() {
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  const tempo = useGraphStore((s) => s.tempo);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const toggleLiveMode = useGraphStore((s) => s.toggleArrangementLiveMode);
  const [follow, setFollow] = useState(true);
  // Session-local like Follow: a tool, not part of the song.
  const [paint, setPaint] = useState(false);
  // Where the timeline puts the Audio Loop clip inspector while Audio Loop
  // clips are selected (ArrangementTimeline's inspectorSlot).
  const [inspectorSlot, setInspectorSlot] = useState<HTMLDivElement | null>(null);
  // The tempo map the transport is playing, for the m:ss readouts.
  const tempoMap = useMemo(
    () => buildTempoMap(tempo, tempoPointsInEffect(arrangement, liveMode)),
    [tempo, arrangement, liveMode]
  );

  // The playhead readout is written imperatively, never through React
  // state: it changes at ~30Hz (conventions.md's live-data rule).
  const positionRef = useRef<HTMLSpanElement>(null);
  const redrawPosition = useLiveFrame([{ channel: "transport", key: "ppqPosition" }], () => {
    const el = positionRef.current;
    if (el) el.textContent = formatPosition(liveStore.get("transport", "ppqPosition") ?? 0, arrangement, tempoMap);
  });
  const positionRefCallback = useCallback(
    (el: HTMLSpanElement | null) => {
      positionRef.current = el;
      redrawPosition();
    },
    [redrawPosition]
  );
  useEffect(() => redrawPosition(), [tempoMap, arrangement, redrawPosition]);

  const songBars = barNumberAt(arrangement, songLengthBeats(arrangement)) - 1;
  const empty = !hasSong(arrangement);

  // "+ Marker" drops a marker at the playhead, snapped down.
  function addMarkerAtPlayhead() {
    const ppq = liveStore.get("transport", "ppqPosition") ?? 0;
    const at = snapGrid(arrangement).floor(ppq);
    if (canAddMarker(arrangement, at)) void commitArrangement(addMarker(arrangement, at));
  }

  return (
    <div className="arrangement-panel">
      <DockHeader
        meta={
          <>
            <span ref={positionRefCallback} className="arrangement-panel__position" title="Playhead: bar.beat and minutes:seconds" />
            <span title="Song end: drag the End flag on the ruler, or right-click the ruler">
              {empty
                ? "No song end"
                : `${songBars} ${songBars === 1 ? "bar" : "bars"}, ${formatClock(tempoMap.secondsAt(songLengthBeats(arrangement)))}`}
            </span>
          </>
        }
        tools={
          <>
            <div ref={setInspectorSlot} className="arrangement-panel__inspector" />
            <DockFieldLabel>Snap</DockFieldLabel>
            <Select
              className="arrangement-panel__snap"
              options={SNAP_OPTIONS}
              value={arrangement.snap}
              onChange={(v) => void commitArrangement(setSnap(arrangement, v))}
            />
            <DockSeparator />
            {/* Live, Loop and Follow use the shared accent "selected" chip:
                purple is reserved for control and modulation. Loop is off limits with no
                song end, and means nothing while Live. */}
            <button
              type="button"
              className={chipButtonClass(liveMode ? "selected" : "neutral")}
              onClick={() => void toggleLiveMode()}
              title={
                liveMode
                  ? "Live: the arrangement is ignored. Click to play the arrangement again"
                  : "Play live: ignore the arrangement, switches and knobs run free, Audio Loops loop again"
              }
            >
              Live
            </button>
            <button
              type="button"
              disabled={empty || liveMode}
              className={chipButtonClass(arrangement.loopEnabled && !empty && !liveMode ? "selected" : "neutral")}
              onClick={() => void commitArrangement(setLoopEnabled(arrangement, !arrangement.loopEnabled))}
              title={
                empty
                  ? "Set a song end first"
                  : liveMode
                    ? "Not used while Live"
                    : "Loop the loop region instead of stopping at the song end"
              }
            >
              Loop
            </button>
            <button
              type="button"
              className={chipButtonClass(follow ? "selected" : "neutral")}
              onClick={() => setFollow((f) => !f)}
              title="Keep the playhead in view while playing"
            >
              Follow
            </button>
            <button
              type="button"
              className={chipButtonClass(paint ? "selected" : "neutral")}
              onClick={() => setPaint((p) => !p)}
              title="Drag on an automation clip to paint a flat step into each grid cell. Alt-drag paints without this on"
            >
              Paint
            </button>
            <button
              type="button"
              className={chipButtonClass("neutral")}
              onClick={addMarkerAtPlayhead}
              title="Add a named marker at the playhead"
            >
              + Marker
            </button>
          </>
        }
      />
      {/* Live keeps every edit working, only dims the lanes: they still
          hold the song, they just don't drive playback right now. */}
      <div className={`arrangement-panel__body ${liveMode ? "arrangement-panel__body--live" : ""}`}>
        <ArrangementTimeline follow={follow} paint={paint} inspectorSlot={inspectorSlot} />
      </div>
    </div>
  );
}
