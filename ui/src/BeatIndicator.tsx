/**
 * The app-wide beat/bar readout living in the Toolbar (App.tsx) — the one
 * place "on top of the software" that's visible regardless of canvas pan/
 * zoom or which group scope the user is currently inside of, unlike the
 * per-node playhead highlights PianoRollPlayhead (nodes/pianoRollShared.tsx)
 * draws inside a PianoRoll/Sequencer node's own grid.
 *
 * Reads the live `transport` channel's `ppqPosition` (transport position in
 * quarter notes, pushed at ~30Hz — see live/liveStore.ts) and
 * renders a short cycle of bars, one dot per count of the bar under the
 * playhead: seven in 7/8, each an eighth long. Bars come from the arrangement's meter map (bar 1's meter,
 * then every time signature change), the same bars the Arrangement ruler
 * and the backend's TransportState count. Long bars show fewer bars per
 * cycle so the readout stays a sane width.
 *
 * Isolated in its own memoized component and drawn imperatively: the
 * ppqPosition tick moves the highlighted dot and the label through
 * refs, once per animation frame, and re-renders nothing. React renders it
 * again only when play/stop flips, or when the playhead enters a bar of a
 * different length.
 */
import { memo, useLayoutEffect, useMemo, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { TOOLBAR_BOX_CLASS } from "@/lib/toolbarBox";
import { barAt } from "@/arrangement/arrangementMath";

function barsPerCycle(beatsPerBar: number): number {
  return beatsPerBar <= 6 ? 4 : beatsPerBar <= 12 ? 2 : 1;
}

function dotClassName(bar: number, b: number, barIndex: number, beatInBar: number, isPlaying: boolean): string {
  const isDownbeat = b === 0;
  const isCurrent = bar === barIndex && b === beatInBar;
  const isPast = bar < barIndex || (bar === barIndex && b < beatInBar);
  const sizeClass = isDownbeat ? "beat-indicator__dot--downbeat" : "beat-indicator__dot--offbeat";
  if (isCurrent) {
    return `beat-indicator__dot ${sizeClass} ${isPlaying ? (isDownbeat ? "beat-indicator__dot--amber" : "beat-indicator__dot--accent") : "beat-indicator__dot--idle"}`;
  }
  return `beat-indicator__dot ${sizeClass} ${isPast ? "beat-indicator__dot--past" : "beat-indicator__dot--future"}`;
}

function BeatIndicatorImpl() {
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const baseBeatsPerBar = useGraphStore((s) => s.arrangement.beatsPerBar);
  const baseBeatUnit = useGraphStore((s) => s.arrangement.beatUnit);
  const meterChanges = useGraphStore((s) => s.arrangement.meterChanges);
  const meter = useMemo(
    () => ({ beatsPerBar: baseBeatsPerBar, beatUnit: baseBeatUnit, meterChanges }),
    [baseBeatsPerBar, baseBeatUnit, meterChanges]
  );
  // The count of the bar under the playhead: the dot layout. Changes only
  // when the playhead enters a bar with another count.
  const [beatsPerBar, setBeatsPerBar] = useState(baseBeatsPerBar);
  const cycleBars = barsPerCycle(beatsPerBar);
  const rootRef = useRef<HTMLDivElement>(null);
  const labelRef = useRef<HTMLSpanElement>(null);
  const dotRefs = useRef<Array<HTMLSpanElement | null>>([]);
  // The beat and play state the dot classes were last written for, so the
  // class writes happen once per beat, not once per tick.
  const written = useRef({ beat: "", playing: null as boolean | null, currentDot: -1 });

  const redraw = useLiveFrame([{ channel: "transport", key: "ppqPosition" }], () => {
    const ppqPosition = liveStore.get("transport", "ppqPosition") ?? 0;
    const bar = barAt(meter, ppqPosition);
    if (bar.numerator !== beatsPerBar) {
      setBeatsPerBar(bar.numerator);   // re-renders the dots, which redraws
      return;
    }
    const beatInBar = Math.min(bar.numerator - 1, Math.max(0, Math.floor((ppqPosition - bar.start) / bar.unit + 1e-6)));
    const barIndex = bar.bar % cycleBars;
    const BEATS_PER_BAR = beatsPerBar;
    const BARS_PER_CYCLE = cycleBars;
    const beat = `${bar.bar}:${beatInBar}:${beatsPerBar}`;
    const w = written.current;

    if (beat !== w.beat || isPlaying !== w.playing) {
      w.beat = beat;
      w.playing = isPlaying;
      for (let bar = 0; bar < BARS_PER_CYCLE; bar++) {
        for (let b = 0; b < BEATS_PER_BAR; b++) {
          const dot = dotRefs.current[bar * BEATS_PER_BAR + b];
          if (dot) dot.className = dotClassName(bar, b, barIndex, beatInBar, isPlaying);
        }
      }
      w.currentDot = barIndex * BEATS_PER_BAR + beatInBar;
      const label = `${barIndex + 1}.${beatInBar + 1}`;
      if (labelRef.current && labelRef.current.textContent !== label) labelRef.current.textContent = label;
      if (rootRef.current) {
        rootRef.current.title = `Bar ${barIndex + 1} of ${BARS_PER_CYCLE}, beat ${beatInBar + 1} of ${BEATS_PER_BAR}`;
      }
    }
  });
  // Play/stop, a new dot layout or a meter edit change how the same
  // position is drawn.
  useLayoutEffect(() => {
    written.current.beat = "";
    redraw();
  }, [isPlaying, beatsPerBar, meter, redraw]);

  return (
    <div ref={rootRef} className={`${TOOLBAR_BOX_CLASS} beat-indicator`}>
      <span ref={labelRef} className="beat-indicator__label" />
      <div className="beat-indicator__bars">
        {Array.from({ length: cycleBars }, (_, bar) => (
          <div key={bar} className="beat-indicator__bar">
            {Array.from({ length: beatsPerBar }, (_, b) => (
              <span
                key={b}
                ref={(el) => {
                  dotRefs.current[bar * beatsPerBar + b] = el;
                }}
                className="beat-indicator__dot"
              />
            ))}
          </div>
        ))}
      </div>
    </div>
  );
}
export const BeatIndicator = memo(BeatIndicatorImpl);
