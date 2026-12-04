/**
 * The Arrangement panel's two song-wide rows in the pinned header: the
 * time signature row (bar 1's meter, then a chip at every change) and the
 * tempo lane (the project tempo at beat 0, then tempo points that jump or
 * ramp). See the removed spec 2026-11-09-tempo-map-time-signature-design (git history).
 *
 * Both edit the Arrangement through arrangementMath.ts's pure helpers,
 * previewing a drag in the timeline's draft and committing once on
 * release, like every other gesture in the panel. The one exception is the
 * point at beat 0: it IS the project tempo, so it previews locally and
 * commits through store.setTempo, the toolbar's own path.
 *
 * Both rows are hidden by default. The toolbar's BPM and Sig fields add
 * them (right-click, "Add to Arrangement", TransportBar.tsx), and removing
 * one deletes its points or changes, like removing a knob's lane.
 *
 * The tempo readout in the lane's label follows the playhead imperatively
 * (useLiveFrame), never through React state.
 */
import { useLayoutEffect, useMemo, useRef, useState } from "react";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import type { Arrangement } from "@/types";
import { ARRANGEMENT_LIMITS } from "@/types";
import type { ArrangementMenuItem } from "@/arrangement/ArrangementMenu";
import { beginGesture, changeGuard } from "@/arrangement/gesture";
import { RenameInput } from "@/arrangement/RenameInput";
import {
  addTempoPoint,
  barAt,
  canAddTempoPoint,
  clampBpm,
  deleteMeterChange,
  deleteTempoPoint,
  formatMeter,
  meterSegments,
  COMMON_METERS,
  moveMeterChange,
  moveTempoPoint,
  setMeterAtBar,
  setMeterRowShown,
  setTempoLaneShown,
  setTempoPoint,
  type SnapGrid,
  type TempoMap,
} from "@/arrangement/arrangementMath";

const TEMPO_ROW_PX = 44;
const PAD_PX = 6;
const LABEL_GAP_PX = 44;   // a point's BPM label shows when the next point is at least this far
const BASE_POINT = 0;      // the selection id of the beat 0 point (real ids are never 0)

type OpenMenu = (x: number, y: number, items: ArrangementMenuItem[]) => void;

function formatBpm(bpm: number): string {
  return String(Math.round(bpm * 10) / 10);
}

// The lane's vertical range: every tempo in the song with some headroom,
// on round tens, at least 40 BPM tall.
function bpmRange(tempo: number, a: Arrangement): { lo: number; hi: number } {
  const bpms = [tempo, ...a.tempoPoints.map((p) => p.bpm)];
  let lo = Math.floor((Math.min(...bpms) - 10) / 10) * 10;
  let hi = Math.ceil((Math.max(...bpms) + 10) / 10) * 10;
  if (hi - lo < 40) {
    const mid = (hi + lo) / 2;
    lo = mid - 20;
    hi = mid + 20;
  }
  lo = Math.max(ARRANGEMENT_LIMITS.minBpm, lo);
  hi = Math.min(ARRANGEMENT_LIMITS.maxBpm, Math.max(lo + 10, hi));
  return { lo, hi };
}

// --- time signature row ---------------------------------------------------------

type Meter = { numerator: number; denominator: number };

export function MeterRow({
  arrangement,
  stored,
  pxPerBeat,
  contentBeats,
  beatAtClientX,
  setDraft,
  commit,
  openMenu,
}: {
  arrangement: Arrangement;
  stored: Arrangement;
  pxPerBeat: number;
  contentBeats: number;
  beatAtClientX: (clientX: number) => number;
  setDraft: (a: Arrangement | null) => void;
  commit: (a: Arrangement) => void;
  openMenu: OpenMenu;
}) {
  const segments = meterSegments(arrangement).filter((s) => s.start < contentBeats);

  // The bar line nearest the pointer, in `ref`'s meter.
  function nearestBar(ref: Arrangement, clientX: number): number {
    const beat = beatAtClientX(clientX);
    const bar = barAt(ref, beat);
    return beat - bar.start > bar.beats / 2 ? bar.bar + 1 : bar.bar;
  }

  // The common meters first, then every numerator under its denominator.
  function meterItems(bar: number, current: Meter | null, id: number | null): ArrangementMenuItem[] {
    const choice = (n: number, d: number, label = formatMeter(n, d)): ArrangementMenuItem => ({
      label,
      checked: current !== null && n === current.numerator && d === current.denominator,
      onSelect: () => commit(setMeterAtBar(stored, bar, n, d)),
    });
    const choices: ArrangementMenuItem[] = COMMON_METERS.map(([n, d]) => choice(n, d));
    ARRANGEMENT_LIMITS.denominators.forEach((d, i) => {
      choices.push({
        label: `Other /${d}`,
        separatorBefore: i === 0,
        checked: current !== null && current.denominator === d && !COMMON_METERS.some(([n, cd]) => n === current.numerator && cd === d),
        childGrid: true,
        children: Array.from({ length: ARRANGEMENT_LIMITS.maxNumerator }, (_, k) => choice(k + 1, d)),
      });
    });
    const items: ArrangementMenuItem[] = [{ label: bar === 0 ? "Time signature of bar 1" : `Time signature at bar ${bar + 1}`, children: choices }];
    if (id !== null) items.push({ label: "Delete", danger: true, separatorBefore: true, onSelect: () => commit(deleteMeterChange(stored, id)) });
    return items;
  }

  function onRowContextMenu(e: React.MouseEvent) {
    e.preventDefault();
    const bar = nearestBar(stored, e.clientX);
    const existing = stored.meterChanges.find((m) => m.bar === bar);
    openMenu(e.clientX, e.clientY, meterItems(bar, null, existing?.id ?? null));
  }

  function onChipPointerDown(e: React.PointerEvent, bar: number, meter: Meter, id: number | null) {
    if (e.button !== 0) return;
    e.stopPropagation();
    // Bar 1's meter doesn't move: a click opens its menu.
    if (id === null) {
      openMenu(e.clientX, e.clientY, meterItems(0, meter, null));
      return;
    }
    // Bar lines are counted without the change being dragged, since moving
    // it moves every line after it.
    const without = deleteMeterChange(stored, id);
    let next = stored;
    const x = e.clientX;
    const y = e.clientY;
    const changed = changeGuard();
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const toBar = Math.max(1, nearestBar(without, ev.clientX));
        if (!changed(toBar)) return;
        next = moveMeterChange(stored, id, toBar);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else {
          setDraft(null);
          openMenu(x, y, meterItems(bar, meter, id));
        }
      }
    );
  }

  return (
    <div className="arrangement-timeline__row arrangement-timeline__row--meter">
      <div
        className="arrangement-timeline__label"
        title="Time signature: bar 1's, then every change. Right-click the row to add one"
        onContextMenu={(e) => {
          e.preventDefault();
          openMenu(e.clientX, e.clientY, [
            { label: "Remove from Arrangement", danger: true, onSelect: () => commit(setMeterRowShown(stored, false)) },
          ]);
        }}
      >
        Time sig
      </div>
      <div
        className="arrangement-meter"
        onContextMenu={onRowContextMenu}
        onDoubleClick={(e) => {
          const bar = nearestBar(stored, e.clientX);
          openMenu(e.clientX, e.clientY, meterItems(bar, null, stored.meterChanges.find((m) => m.bar === bar)?.id ?? null));
        }}
      >
        {segments.map((seg) => {
          const change = arrangement.meterChanges.find((m) => m.bar === seg.startBar);
          const label = formatMeter(seg.numerator, seg.denominator);
          return (
            <div
              key={change?.id ?? "base"}
              className={`arrangement-meter__chip ${change ? "" : "arrangement-meter__chip--base"}`}
              style={{ left: seg.start * pxPerBeat }}
              onPointerDown={(e) => onChipPointerDown(e, seg.startBar, seg, change?.id ?? null)}
              onContextMenu={(e) => {
                e.preventDefault();
                e.stopPropagation();
                openMenu(e.clientX, e.clientY, meterItems(seg.startBar, seg, change?.id ?? null));
              }}
              title={
                change
                  ? `${label} from bar ${seg.startBar + 1}: drag to another bar, click to change`
                  : `${label} from bar 1: click to change`
              }
            >
              {label}
            </div>
          );
        })}
      </div>
    </div>
  );
}

// --- tempo lane ---------------------------------------------------------------------

export function TempoLaneRow({
  arrangement,
  stored,
  tempo,
  tempoMap,
  active,
  pxPerBeat,
  contentWidth,
  grid,
  beatAtClientX,
  selectedId,
  onSelect,
  setDraft,
  commit,
  setTempo,
  openMenu,
}: {
  arrangement: Arrangement;
  stored: Arrangement;
  tempo: number;
  tempoMap: TempoMap;
  active: boolean;                  // the transport plays the lane: a song, Live off
  pxPerBeat: number;
  contentWidth: number;
  grid: SnapGrid;
  beatAtClientX: (clientX: number) => number;
  selectedId: number | null;
  onSelect: (id: number | null) => void;
  setDraft: (a: Arrangement | null) => void;
  commit: (a: Arrangement) => void;
  setTempo: (bpm: number) => void;
  openMenu: OpenMenu;
}) {
  // Beat 0's drag preview: the project tempo lives outside the arrangement.
  const [baseDraft, setBaseDraft] = useState<number | null>(null);
  const [editing, setEditing] = useState<number | null>(null);
  const base = baseDraft ?? tempo;
  const svgRef = useRef<SVGSVGElement>(null);
  const readoutRef = useRef<HTMLSpanElement>(null);

  // Held steady through a drag (from the committed song), so the scale
  // never shifts under the pointer.
  const { lo, hi } = useMemo(() => bpmRange(tempo, stored), [tempo, stored]);
  const usable = TEMPO_ROW_PX - 1 - 2 * PAD_PX;
  const yOf = (bpm: number) => PAD_PX + ((hi - bpm) / (hi - lo)) * usable;
  const bpmAtY = (y: number) => hi - ((y - PAD_PX) / usable) * (hi - lo);
  const bpmPerPx = (hi - lo) / usable;

  // The live tempo at the playhead, next to the lane name. Redrawn on a
  // tempo edit too: a stopped playhead never ticks.
  const redrawReadout = useLiveFrame([{ channel: "transport", key: "ppqPosition" }], () => {
    const el = readoutRef.current;
    if (!el) return;
    const text = formatBpm(tempoMap.bpmAt(liveStore.get("transport", "ppqPosition") ?? 0));
    if (el.textContent !== text) el.textContent = text;
  });
  useLayoutEffect(() => redrawReadout(), [tempoMap, redrawReadout]);

  const points = arrangement.tempoPoints;

  // Held stretches are flat, then a vertical jump; a ramp is one straight line.
  let path = `M 0 ${yOf(base)}`;
  let prev = base;
  for (const p of points) {
    const x = p.start * pxPerBeat;
    path += p.ramp ? ` L ${x} ${yOf(p.bpm)}` : ` L ${x} ${yOf(prev)} L ${x} ${yOf(p.bpm)}`;
    prev = p.bpm;
  }
  path += ` L ${contentWidth} ${yOf(prev)}`;

  function localY(clientY: number): number {
    const svg = svgRef.current;
    return svg ? clientY - svg.getBoundingClientRect().top : 0;
  }

  function pointItems(id: number): ArrangementMenuItem[] {
    if (id === BASE_POINT) return [{ label: "Set tempo...", detail: "project tempo", onSelect: () => setEditing(BASE_POINT) }];
    const p = stored.tempoPoints.find((x) => x.id === id);
    if (!p) return [];
    return [
      { label: "Set tempo...", onSelect: () => setEditing(id) },
      {
        label: "Ramp from previous point",
        checked: p.ramp,
        onSelect: () => commit(setTempoPoint(stored, id, { ramp: !p.ramp })),
      },
      { label: "Delete", detail: "Del", danger: true, separatorBefore: true, onSelect: () => commit(deleteTempoPoint(stored, id)) },
    ];
  }

  function addAt(clientX: number, clientY: number | null) {
    let beat = grid.snap(beatAtClientX(clientX));
    if (beat <= 0) beat = grid.step;
    const bpm = clientY === null ? tempoMap.bpmAt(beat) : Math.round(bpmAtY(localY(clientY)) * 10) / 10;
    const res = addTempoPoint(stored, beat, bpm);
    if (res.id === null) return;
    commit(res.next);
    onSelect(res.id);
  }

  function onPointPointerDown(e: React.PointerEvent, id: number, start0: number, bpm0: number) {
    if (e.button !== 0) return;
    e.stopPropagation();
    onSelect(id);
    let next = stored;
    let baseNext = bpm0;
    const changed = changeGuard();
    beginGesture(
      e,
      (_dx, dy, ev) => {
        const fine = ev.shiftKey ? 0.1 : 1;
        const bpm = Math.round(Math.max(lo, Math.min(hi, bpm0 - dy * bpmPerPx * fine)) * 10) / 10;
        if (id === BASE_POINT) {
          baseNext = bpm;
          setBaseDraft(bpm);
          return;
        }
        let beat = grid.snap(beatAtClientX(ev.clientX));
        if (beat <= 0) beat = start0;
        if (!changed(`${beat}:${bpm}`)) return;
        next = moveTempoPoint(stored, id, beat, bpm);
        setDraft(next);
      },
      (dragged) => {
        if (id === BASE_POINT) {
          setBaseDraft(null);
          if (dragged && baseNext !== tempo) setTempo(clampBpm(baseNext));
          return;
        }
        if (dragged) commit(next);
        else setDraft(null);
      }
    );
  }

  const handles = [{ id: BASE_POINT, start: 0, bpm: base }, ...points.map((p) => ({ id: p.id, start: p.start, bpm: p.bpm }))];
  const editingHandle = editing === null ? null : handles.find((h) => h.id === editing);

  return (
    <div className={`arrangement-timeline__row arrangement-timeline__row--tempo ${active ? "" : "arrangement-tempo--inactive"}`}>
      <div
        className="arrangement-timeline__label"
        title={
          active
            ? "Tempo: the BPM at the playhead. Double-click the lane to add a point"
            : "Tempo: the points play only with a song end and Live off"
        }
        onContextMenu={(e) => {
          e.preventDefault();
          openMenu(e.clientX, e.clientY, [
            { label: "Remove from Arrangement", danger: true, onSelect: () => commit(setTempoLaneShown(stored, false)) },
          ]);
        }}
      >
        Tempo
        <span ref={readoutRef} className="arrangement-tempo__readout" />
      </div>
      <div
        className="arrangement-tempo"
        onPointerDown={(e) => {
          if (e.button === 0) onSelect(null);
        }}
        onDoubleClick={(e) => addAt(e.clientX, e.clientY)}
        onContextMenu={(e) => {
          e.preventDefault();
          const x = e.clientX;
          const y = e.clientY;
          const beat = Math.max(grid.step, grid.snap(beatAtClientX(x)));
          openMenu(x, y, [
            {
              label: "Add tempo point here",
              detail: `${formatBpm(tempoMap.bpmAt(beat))} BPM`,
              disabled: !canAddTempoPoint(stored, beat),
              onSelect: () => addAt(x, null),
            },
          ]);
        }}
      >
        <svg ref={svgRef} className="arrangement-tempo__svg" width={contentWidth} height={TEMPO_ROW_PX - 1}>
          <path className="arrangement-tempo__line" d={path} />
          {handles.map((h, i) => {
            const x = h.start * pxPerBeat;
            const next = handles[i + 1];
            const showLabel = !next || (next.start - h.start) * pxPerBeat >= LABEL_GAP_PX;
            return (
              <g key={h.id}>
                {showLabel && (
                  <text className="arrangement-tempo__label" x={x + 6} y={Math.max(9, yOf(h.bpm) - 4)}>
                    {formatBpm(h.bpm)}
                  </text>
                )}
                <circle
                  className={`arrangement-tempo__point ${selectedId === h.id ? "arrangement-tempo__point--selected" : ""}`}
                  cx={x}
                  cy={yOf(h.bpm)}
                  r={selectedId === h.id ? 4.5 : 3.5}
                  onPointerDown={(e) => onPointPointerDown(e, h.id, h.start, h.bpm)}
                  onDoubleClick={(e) => {
                    e.stopPropagation();
                    setEditing(h.id);
                  }}
                  onContextMenu={(e) => {
                    e.preventDefault();
                    e.stopPropagation();
                    onSelect(h.id);
                    openMenu(e.clientX, e.clientY, pointItems(h.id));
                  }}
                >
                  <title>
                    {h.id === BASE_POINT
                      ? `${formatBpm(h.bpm)} BPM, the project tempo: drag up or down (Shift: fine), double-click to type`
                      : `${formatBpm(h.bpm)} BPM at bar ${barAt(stored, h.start).bar + 1}: drag to move (Shift: fine), double-click to type`}
                  </title>
                </circle>
              </g>
            );
          })}
        </svg>
        {editingHandle && (
          <div className="arrangement-tempo__edit" style={{ left: editingHandle.start * pxPerBeat + 6 }}>
            <RenameInput
              initial={formatBpm(editingHandle.bpm)}
              onDone={(value) => {
                const bpm = value === null ? NaN : Number(value);
                if (Number.isFinite(bpm) && bpm > 0) {
                  if (editingHandle.id === BASE_POINT) setTempo(clampBpm(bpm));
                  else commit(setTempoPoint(stored, editingHandle.id, { bpm }));
                }
                setEditing(null);
              }}
            />
          </div>
        )}
      </div>
    </div>
  );
}
