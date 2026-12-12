/**
 * Sequencer node step lane: gate strip and value lane.
 * Lens tabs pick the value drawn. Gestures live in useStepGestures.
 * Swung gates and snapped pitches show as hints.
 * Lens is session-only.
 */
import {
  memo,
  useCallback,
  useLayoutEffect,
  useRef,
  type PointerEvent as ReactPointerEvent,
  type ReactNode,
  type WheelEvent as ReactWheelEvent,
} from "react";
import { PianoRollPlayhead } from "@/nodes/pianoRollShared";
import { KnobValueText } from "@/lib/knob/Knob";
import { TabStrip } from "@/lib/TabStrip";
import { findStep, playedStepOffset } from "@/nodes/sequencerShared";
import { clamp } from "@/lib/math";
import { ROW_LABELS, ROW_SPECS, VALUE_ROWS, fractionOf, viewRangeFor } from "@/nodes/sequencerEdit";
import { DEFAULT_LENS, useSequencerView } from "@/nodes/sequencerView";
import { SequencerStepCell } from "@/nodes/SequencerStepCell";
import { SequencerStepMenu } from "@/nodes/SequencerStepMenu";
import { seamNear, useStepGestures, type StepGeometry } from "@/nodes/useStepGestures";
import { useSequencerLiveMods } from "@/nodes/sequencerLiveMod";
import type { MidiNoteDescriptor, ParamDescriptor } from "@/types";

// Min step width. Slower rates widen columns.
export const COLUMN_W = 30;
const GATE_H = 18;
const LANE_H = 56;
const STEP_AREA_H = GATE_H + LANE_H;
// Swung gate offset: a hint, not to scale.
const GATE_SWING_PX = 7;

// Alt+wheel is left for the lane's nudge.
function scrollStepsWithWheel(e: ReactWheelEvent<HTMLDivElement>) {
  if (e.altKey) return;
  const el = e.currentTarget;
  if (el.scrollWidth <= el.clientWidth) return;
  el.scrollLeft += e.deltaX !== 0 ? e.deltaX : e.deltaY;
}

// One-bar step window with a drawn scrollbar.
// Not native: composited scrollers cost layers on big graphs.
// Node drag p95 fell 53 to 36 ms.
function StepWindow({ width, scrolls, children }: { width: number; scrolls: boolean; children: ReactNode }) {
  const areaRef = useRef<HTMLDivElement>(null);
  const trackRef = useRef<HTMLDivElement>(null);
  const thumbRef = useRef<HTMLDivElement>(null);

  // Thumb size and position from scroll state.
  const syncThumb = useCallback(() => {
    const area = areaRef.current;
    const thumb = thumbRef.current;
    if (!area || !thumb) return;
    const range = area.scrollWidth - area.clientWidth;
    const thumbW = Math.max(16, (area.clientWidth / area.scrollWidth) * area.clientWidth);
    thumb.style.width = `${thumbW}px`;
    thumb.style.transform = `translateX(${range > 0 ? (area.scrollLeft / range) * (area.clientWidth - thumbW) : 0}px)`;
  }, []);

  useLayoutEffect(() => {
    const area = areaRef.current;
    if (!scrolls || !area) return;
    syncThumb();
    area.addEventListener("scroll", syncThumb, { passive: true });
    const ro = new ResizeObserver(syncThumb);
    ro.observe(area);
    if (area.firstElementChild) ro.observe(area.firstElementChild);
    return () => {
      area.removeEventListener("scroll", syncThumb);
      ro.disconnect();
    };
  }, [scrolls, syncThumb]);

  // Pointer deltas are divided by canvas zoom.
  function scrollPerTrackPx(): { area: HTMLDivElement; perPx: number; zoom: number } | null {
    const area = areaRef.current;
    const thumb = thumbRef.current;
    if (!area || !thumb) return null;
    const free = area.clientWidth - thumb.offsetWidth;
    const zoom = area.offsetWidth > 0 ? area.getBoundingClientRect().width / area.offsetWidth : 1;
    return { area, perPx: free > 0 ? (area.scrollWidth - area.clientWidth) / free : 0, zoom: zoom > 0 ? zoom : 1 };
  }

  function dragThumb(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0) return;
    e.stopPropagation();
    const g = scrollPerTrackPx();
    if (!g) return;
    const startX = e.clientX;
    const startScroll = g.area.scrollLeft;
    const target = e.currentTarget;
    target.setPointerCapture(e.pointerId);
    const move = (ev: globalThis.PointerEvent) => {
      g.area.scrollLeft = startScroll + ((ev.clientX - startX) / g.zoom) * g.perPx;
    };
    const up = () => {
      target.removeEventListener("pointermove", move);
      target.removeEventListener("pointerup", up);
      target.removeEventListener("pointercancel", up);
    };
    target.addEventListener("pointermove", move);
    target.addEventListener("pointerup", up);
    target.addEventListener("pointercancel", up);
  }

  function jumpTrack(e: ReactPointerEvent<HTMLDivElement>) {
    if (e.button !== 0 || e.target !== trackRef.current) return;
    const g = scrollPerTrackPx();
    const track = trackRef.current;
    if (!g || !track || !thumbRef.current) return;
    const x = (e.clientX - track.getBoundingClientRect().left) / g.zoom;
    g.area.scrollLeft = (x - thumbRef.current.offsetWidth / 2) * g.perPx;
  }

  return (
    <>
      <div
        ref={areaRef}
        className={`nodrag nopan nowheel sequencer-node__step-area${scrolls ? " sequencer-node__step-area--scrolls" : ""}`}
        style={{ width }}
        onWheel={scrollStepsWithWheel}
      >
        {children}
      </div>
      {scrolls && (
        <div ref={trackRef} className="nodrag nopan sequencer-node__step-bar" style={{ width }} onPointerDown={jumpTrack}>
          <div ref={thumbRef} className="sequencer-node__step-thumb" onPointerDown={dragThumb} />
        </div>
      )}
    </>
  );
}

export interface SequencerLaneProps {
  nodeId: number;
  notes: MidiNoteDescriptor[];
  numSteps: number;
  // Window and column widths, px.
  windowW: number;
  columnW: number;
  stepLengthBeats: number;
  stepsPerBeat: number;
  patternLengthBeats: number;
  anchorPpq: number;
  oneShot: boolean;
  // Swing 0..1, scale intervals, Forward flag.
  swing: number;
  scaleIntervals: number[] | null;
  // Pitch Mod set value.
  pitchMod: number;
  params: ParamDescriptor[];
  forward: boolean;
  onCommit: (notes: MidiNoteDescriptor[]) => void;
}

function SequencerLaneImpl({
  nodeId,
  notes,
  numSteps,
  windowW,
  columnW,
  stepLengthBeats,
  stepsPerBeat,
  patternLengthBeats,
  anchorPpq,
  oneShot,
  swing,
  scaleIntervals,
  pitchMod,
  params,
  forward,
  onCommit,
}: SequencerLaneProps) {
  const lens = useSequencerView((s) => s.lens[nodeId] ?? DEFAULT_LENS);
  const setLens = useSequencerView((s) => s.setLens);
  const spec = ROW_SPECS[lens];
  const view = viewRangeFor(lens);
  const zero = spec.bipolar ? fractionOf(0, view) : 0;
  const snapping = lens === "pitch" && scaleIntervals !== null;

  const gridRef = useRef<HTMLDivElement | null>(null);
  const liveMods = useSequencerLiveMods(nodeId, params, gridRef);
  const lensLive = liveMods.rows.has(lens);
  // Tick value for a lit step, null for none.
  const liveTick = (raw: number): "var" | number | null => {
    if (!lensLive) return null;
    if (lens !== "pitch") return "var";
    return playedStepOffset(raw, liveMods.pitch, scaleIntervals) + liveMods.pitch;
  };

  // Canvas zoom is divided out.
  function geometry(): StepGeometry | null {
    const grid = gridRef.current;
    if (!grid) return null;
    const rect = grid.getBoundingClientRect();
    const zoom = rect.height > 0 ? rect.height / STEP_AREA_H : 1;
    return {
      stepAt: (x) => clamp(Math.floor((x - rect.left) / (columnW * zoom)), 0, numSteps - 1),
      rowAt: (y) => ((y - rect.top) / zoom < GATE_H ? "gate" : lens),
      fractionAt: (_row, y) => 1 - ((y - rect.top) / zoom - GATE_H) / LANE_H,
      rowHeight: () => LANE_H,
      seamAt: (x) => seamNear((x - rect.left) / zoom, columnW, zoom, numSteps),
      zoom: () => zoom,
    };
  }

  const gestures = useStepGestures({ notes, numSteps, stepLengthBeats, geometry, commit: onCommit });
  const { wheelRef } = gestures;
  const setGridRef = useCallback(
    (el: HTMLDivElement | null) => {
      gridRef.current = el;
      wheelRef(el);
    },
    [wheelRef]
  );

  const hoverStep = gestures.hover?.step ?? null;
  let readout = "";
  if (gestures.hoverSeam !== null) {
    readout = `Tie into step ${gestures.hoverSeam + 2}`;
  } else if (hoverStep !== null && hoverStep < numSteps) {
    const lit = gestures.isOn(hoverStep);
    const v = gestures.shownValue(lens, hoverStep);
    let text = lit && v !== null ? spec.format(v) : lit ? "on" : "off";
    if (lit && v !== null && snapping) {
      const played = playedStepOffset(v, pitchMod, scaleIntervals);
      if (played !== v) text = `${spec.format(v)} > ${spec.format(played)}`;
    }
    const tick = lit && v !== null ? liveTick(v) : null;
    if (typeof tick === "number") text += `, live ${spec.format(clamp(tick, view.min, view.max))}`;
    readout = `Step ${hoverStep + 1}  ${text}`;
  }

  const menuStep = gestures.menuTarget?.step;
  const editStep = gestures.editTarget?.step ?? null;

  return (
    <div className="sequencer-lane">
      <TabStrip
        size="node"
        label="Step lane lens"
        className="sequencer-lane__tabs"
        tabs={VALUE_ROWS.map((row) => ({
          id: row,
          label: ROW_LABELS[row],
          title: `Draw ${ROW_LABELS[row]} in the lane`,
          className: `sequencer-lane__tab--${row}`,
        }))}
        value={lens}
        onChange={(row) => setLens(nodeId, row)}
        trailing={<span className="sequencer-lane__readout">{readout}</span>}
      />

      <StepWindow width={windowW} scrolls={numSteps * columnW > windowW + 0.5}>
        <SequencerStepMenu gestures={gestures} note={menuStep === undefined ? undefined : findStep(notes, menuStep, stepLengthBeats)}>
          <div
            ref={setGridRef}
            className="sequencer-lane__grid"
            style={{ width: numSteps * columnW, height: STEP_AREA_H }}
            onPointerDown={gestures.onPointerDown}
            onPointerMove={gestures.onPointerMove}
            onPointerLeave={gestures.onPointerLeave}
            onDoubleClick={gestures.onDoubleClick}
          >
            {spec.bipolar && <div className="sequencer-lane__zero" style={{ top: GATE_H + (1 - zero) * LANE_H }} />}
            {Array.from({ length: numSteps }, (_, step) => {
              const on = gestures.isOn(step);
              const raw = on ? gestures.shownValue(lens, step) : null;
              const played = raw !== null && snapping ? playedStepOffset(raw, pitchMod, scaleIntervals) : raw;
              return (
                <div
                  key={step}
                  className={`sequencer-node__step-column${step % stepsPerBeat === 0 ? " sequencer-node__step-column--beat-boundary" : ""}${
                    hoverStep === step ? " sequencer-node__step-column--hover" : ""
                  }`}
                  style={{ width: columnW }}
                >
                  <SequencerStepCell
                    row="gate"
                    className="sequencer-lane__gate-cell"
                    width={columnW}
                    height={GATE_H}
                    on={on}
                    tie={gestures.tieOf(step)}
                    gateShift={step % 2 === 1 ? Math.round(swing * GATE_SWING_PX) : 0}
                    seamHint={gestures.hoverSeam === step ? `Tie into step ${step + 2}` : undefined}
                  />
                  <SequencerStepCell
                    row={lens}
                    className="sequencer-lane__value-cell"
                    width={columnW}
                    height={LANE_H}
                    value={played}
                    ghost={snapping && raw !== null && played !== raw ? raw : null}
                    live={raw === null ? null : liveTick(raw)}
                    viewMin={view.min}
                    viewMax={view.max}
                  />
                </div>
              );
            })}
            <PianoRollPlayhead
              numSteps={numSteps}
              patternLengthBeats={patternLengthBeats}
              rowCount={1}
              cellPx={columnW}
              rowPx={STEP_AREA_H}
              labelWidthPx={0}
              stepLengthBeats={stepLengthBeats}
              anchorPpq={anchorPpq}
              oneShot={oneShot}
              stepNodeId={forward ? undefined : nodeId}
            />
            {gestures.edit.editing && editStep !== null && (
              <div
                className="sequencer-lane__edit"
                style={{ left: editStep * columnW, top: GATE_H + 2 }}
                onPointerDown={(e) => e.stopPropagation()}
              >
                <KnobValueText edit={gestures.edit}>{null}</KnobValueText>
              </div>
            )}
          </div>
        </SequencerStepMenu>
      </StepWindow>
    </div>
  );
}

export const SequencerLane = memo(SequencerLaneImpl);
