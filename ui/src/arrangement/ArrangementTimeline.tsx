/**
 * The Arrangement timeline: loop bar, ruler, markers, lanes, playhead.
 *
 * Gestures build the next Arrangement with arrangementMath.ts helpers.
 * Drags preview in `draft`. Release commits one undo step.
 *
 * Selection spans lane kinds: selectedClips plus audioSelection.
 * groupSelection.ts holds the group edits.
 * Modifiers: Ctrl adds, Shift removes, Alt frees or cuts.
 * Ctrl selection runs in the capture phase, over any lane.
 *
 * Playhead and Follow are imperative via useLiveFrame.
 */
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { useGraphStore, useNodesIgnoringPosition, type LoomNode } from "@/store";
import { LABELS } from "@/Palette";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { PORT_COLORS } from "@/lib/portColors";
import { fractionToValue, valueToFraction } from "@/lib/knob/Knob";
import { formatParamValue, paramFormatFor } from "@/lib/paramFormat";
import type { Arrangement, ArrangementClip } from "@/types";
import { ArrangementMenu, type ArrangementColorPicker, type ArrangementMenuItem } from "@/arrangement/ArrangementMenu";
import { AutomationClipCurve } from "@/arrangement/AutomationClipCurve";
import { ProvisionalLaneRow, RecordingTakeOverlay } from "@/arrangement/RecordingTakeOverlay";
import { createPortal } from "react-dom";
import { AudioLoopLane } from "@/arrangement/AudioLoopLane";
import { PianoRollLane } from "@/arrangement/PianoRollLane";
import { pianoRollNotesEndBeats } from "@/nodes/pianoRollShared";
import { modInputPorts } from "@/nodes/audioSwitchShared";
import { RenameInput } from "@/lib/RenameInput";
import { RulerTicks, TimeGrid } from "@/arrangement/ArrangementRuler";
import { MeterRow, TempoLaneRow } from "@/arrangement/TempoLane";
import { AUDIO_LOOP_SONG_MAX_BEATS, audioLoopClipId, audioLoopContentEndBeats, useWholeFileWaveforms } from "@/nodes/audioLoopShared";
import { AudioLoopClipInspector } from "@/nodes/AudioLoopClipInspector";
import { editClips, type ClipEdit, type ClipEditContext } from "@/nodes/audioLoopClipEdits";
import { beginGesture, changeGuard } from "@/arrangement/gesture";
import { flatPoints, invertPointsX, invertPointsY } from "@/arrangement/automationMath";
import {
  addToSelection,
  clampGroupDelta,
  copyGroup,
  deleteGroup,
  liveAudioSelection,
  moveGroup,
  NO_AUDIO_SELECTION,
  pasteGroup,
  selectionPlaces,
  toggleInSelection,
  type AudioSelection,
  type ClipHit,
  type GroupClipboard,
  type GroupEdit,
  type Selection,
  type TracksOf,
} from "@/arrangement/groupSelection";
import {
  barAt,
  barCeil,
  barNumberAt,
  buildTempoMap,
  deleteTempoPoint,
  snapGrid,
  tempoPointsInEffect,
  formatClock,
  addClip,
  addMarker,
  canAddMarker,
  clipEnd,
  clipRefKey,
  contentEndBeats,
  deleteMarker,
  findLane,
  gapAt,
  hasSong,
  laneDrawnHeight,
  laneHeight,
  laneKey,
  LANE_MIN_HEIGHT,
  LANE_MAX_HEIGHT,
  markerSpans,
  landClips,
  moveClips,
  moveLane,
  moveMarker,
  renameClip,
  renameMarker,
  resizeClip,
  resolvedLoop,
  setClipPoints,
  setClipsColour,
  setClipsValue,
  setLaneCollapsed,
  setLaneColour,
  setLaneHeight,
  setLoopRegion,
  setMarkerColour,
  setSongEnd,
  songLengthBeats,
  splitClip,
  type ClipRef,
} from "@/arrangement/arrangementMath";

// Module level, so it outlives closing the panel.
let clipClipboard: GroupClipboard | null = null;

const LABEL_WIDTH = 150;
const BASE_PX_PER_BEAT = 12;
const ZOOM_STEP = 1.25;
const TAIL_BEATS = 32;   // keeps the song end grabbable
const LOOP_ROW_PX = 12;
const CLIP_INSETS_PX = 8;   // .arrangement-clip insets plus borders
const CLIP_MIN_PX = 2;
const CLIP_LABEL_MIN_PX = 24;   // narrower clips hide their label
const RULER_ROW_PX = 30;   // bars on top, m:ss below
const MIDI_TRIGGER_IN_PORT = 9;   // MidiSwitchOutputProcessor::triggerInPortId
const MODE_NAMES = ["Manual", "Rotation", "Random", "Trigger"];
const NO_AUDIO_IDS = new Set<string>();
// Ctrl+press on these starts no marquee.
const NO_MARQUEE_FROM =
  ".arrangement-timeline__header, .arrangement-timeline__label, .audio-loop-editor__track-labels, input, button, select";
const CLIP_ELEMENTS = "[data-arrangement-clip], [data-audio-clip]";
const AUDIO_TRACK_LANE = "audio-loop-editor__track-lane";
const AUTOMATION_CURVE = ".automation-curve";
const AUTOMATION_POINT = ".automation-curve__point";

interface MenuState {
  x: number;
  y: number;
  items: ArrangementMenuItem[];
}

type Renaming = { kind: "marker"; id: number } | { kind: "clip"; lane: string; id: number } | null;

interface LaneInfo {
  key: string;                 // laneKey
  automation: boolean;
  audioLoop: boolean;
  pianoRoll: boolean;
  nodeId: number;
  node: LoomNode | undefined;
  label: string;
  groupPath: string;
  height: number;              // drawn height, laneHeight()
  collapsed: boolean;
  colour: string;              // "#rrggbb", the lane's own
  // Switch lanes.
  isMidi: boolean;
  inputs: { port: number; index: number; source: string | null }[];
  modeName: string;
  // Automation lanes: the knob it drives, and its value readout.
  paramId: number;
  paramName: string;
  // Stepped params: step count, see AutomationClipCurve.
  steps?: number;
  knobFraction: number;
  formatFraction: (fraction: number) => string;
}

// Typed once for inline CSS custom properties.
// Mixer strip params take their input's name: input N is port 2N-1.
const MIXER_STRIP_PARAM = /^(Level|Mute|Rec) (\d+)$/;

function laneParamName(node: LoomNode | undefined, paramName: string): string {
  const m = node?.data.kind === "mixer" ? MIXER_STRIP_PARAM.exec(paramName) : null;
  if (!m) return paramName;
  const port = node?.data.ports.find((p) => p.id === 2 * Number(m[2]) - 1);
  return port && port.name !== `Audio In ${m[2]}` ? `${port.name} ${m[1]}` : paramName;
}

// Matches the node header, not the raw kind.
function unnamedNodeLabel(node: LoomNode): string {
  return node.data.pluginName || (LABELS as Record<string, string>)[node.data.kind] || node.data.kind;
}

function cssVars(vars: Record<string, string>): React.CSSProperties {
  return vars as unknown as React.CSSProperties;
}

// Null when the colours differ.
function sharedColour(colours: string[]): string | null {
  return colours.length > 0 && colours.every((c) => c === colours[0]) ? colours[0] : null;
}

// Keys typed into fields never trigger timeline shortcuts.
function isTextEntry(target: EventTarget | null): boolean {
  return target instanceof HTMLElement && (target.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName));
}

// Reads the clip elements' data attributes.
function clipHitOf(el: Element | null): ClipHit | null {
  if (!(el instanceof HTMLElement)) return null;
  if (el.dataset.arrangementClip !== undefined)
    return { kind: "lane", ref: { lane: el.dataset.arrangementLane ?? "", clipId: Number(el.dataset.arrangementClip) } };
  const owner = el.closest<HTMLElement>("[data-audio-loop-node]");
  if (el.dataset.audioClip === undefined || !owner) return null;
  return { kind: "audio", nodeId: Number(owner.dataset.audioLoopNode), id: el.dataset.audioClip };
}

// `paint`: the Paint toggle, see AutomationClipCurve.
// `inspectorSlot`: header slot for the Audio Loop clip inspector.
export function ArrangementTimeline({
  follow,
  paint,
  inspectorSlot,
}: {
  follow: boolean;
  paint: boolean;
  inspectorSlot: HTMLElement | null;
}) {
  const stored = useGraphStore((s) => s.arrangement);
  const live = useGraphStore((s) => s.arrangementLive);
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const tempo = useGraphStore((s) => s.tempo);
  const setTempo = useGraphStore((s) => s.setTempo);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const edges = useGraphStore((s) => s.edges);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  const commitArrangementAndAudioLoops = useGraphStore((s) => s.commitArrangementAndAudioLoops);
  const seekTransport = useGraphStore((s) => s.seekTransport);
  const resumeLane = useGraphStore((s) => s.resumeArrangementLane);
  const resumeAutomationLane = useGraphStore((s) => s.resumeAutomationLane);
  const setNodeInArrangement = useGraphStore((s) => s.setNodeInArrangement);
  const setParamInArrangement = useGraphStore((s) => s.setParamInArrangement);
  const revealNodeInGraph = useGraphStore((s) => s.revealNodeInGraph);
  const openNodeEditor = useGraphStore((s) => s.openNodeEditor);
  const addAudioLoopTrack = useGraphStore((s) => s.addAudioLoopTrack);
  const setAudioLoopTracks = useGraphStore((s) => s.setAudioLoopTracks);
  const recordingLanes = useGraphStore((s) => s.recordingLanes);
  const nodes = useNodesIgnoringPosition();

  const [draft, setDraft] = useState<Arrangement | null>(null);
  const a = draft ?? stored;
  // Dragged clips float over the others.
  const [lifted, setLifted] = useState(false);

  const zoom = useGraphStore((s) => s.arrangementZoom);
  const setZoom = useGraphStore((s) => s.setArrangementZoom);
  const pxPerBeat = BASE_PX_PER_BEAT * zoom;
  const [selectedClips, setSelectedClips] = useState<ClipRef[]>([]);
  const [audioSelection, setAudioSelection] = useState<AudioSelection>(NO_AUDIO_SELECTION);
  // Group drag offset, drawn by the Audio Loop embeds.
  const [groupDragDelta, setGroupDragDelta] = useState(0);
  // In px inside .arrangement-timeline__inner.
  const [marquee, setMarquee] = useState<{ left: number; top: number; width: number; height: number } | null>(null);
  const [selectedMarker, setSelectedMarker] = useState<number | null>(null);
  // Point id. 0 is the project tempo at beat 0.
  const [selectedTempoPoint, setSelectedTempoPoint] = useState<number | null>(null);
  const [menu, setMenu] = useState<MenuState | null>(null);
  const [renaming, setRenaming] = useState<Renaming>(null);

  const scrollRef = useRef<HTMLDivElement>(null);
  const [viewWidth, setViewWidth] = useState(0);
  useEffect(() => {
    const el = scrollRef.current;
    if (!el) return;
    const ro = new ResizeObserver(() => setViewWidth(el.clientWidth));
    ro.observe(el);
    return () => ro.disconnect();
  }, []);
  const innerRef = useRef<HTMLDivElement>(null);
  const playheadRef = useRef<HTMLDivElement>(null);
  const headerPlayheadRef = useRef<HTMLDivElement>(null);

  const song = songLengthBeats(a);
  const songOn = hasSong(a);
  const loop = resolvedLoop(a);
  // Snap steps count from each bar's start.
  const grid = useMemo(() => snapGrid(a), [a]);
  const step = grid.step;
  // The tempo map the transport actually plays.
  const tempoPointsPlayed = tempoPointsInEffect(a, liveMode);
  const tempoMap = useMemo(() => buildTempoMap(tempo, tempoPointsPlayed), [tempo, tempoPointsPlayed]);
  const spans = useMemo(() => markerSpans(a), [a]);
  const byId = useMemo(() => new Map(nodes.map((n) => [n.data.id, n])), [nodes]);
  const tracksOf: TracksOf = useCallback((nodeId) => byId.get(nodeId)?.data.audioLoopTracks ?? [], [byId]);
  // Drop ids stale after undo.
  // Collapsed lanes hide clips: never leave unseen selections.
  const liveAudio = useMemo(() => {
    const shown = (nodeId: number) => a.lanes.some((l) => l.kind === "audioLoop" && l.nodeId === nodeId && !l.collapsed);
    return liveAudioSelection(audioSelection, (nodeId) => (shown(nodeId) ? tracksOf(nodeId) : []));
  }, [audioSelection, tracksOf, a.lanes]);
  const selection: Selection = useMemo(() => ({ clips: selectedClips, audio: liveAudio }), [selectedClips, liveAudio]);
  // Only the timeline can act on a spread selection.
  const isGroup = selectionPlaces(selection) > 1;

  // --- Audio Loop clip inspector ---
  const [audioPreview, setAudioPreview] = useState<ClipEdit | null>(null);
  const selectedAudioClips = [...liveAudio].flatMap(([nodeId, ids]) =>
    tracksOf(nodeId).flatMap((t, i) => t.clips.filter((c) => ids.has(audioLoopClipId(i, c))))
  );
  const audioWaveforms = useWholeFileWaveforms([...liveAudio.keys()].flatMap((nodeId) => tracksOf(nodeId)));
  const secondsPerBeat = tempo > 0 ? 60 / tempo : 0.5;
  const audioEditContext: ClipEditContext = {
    secondsPerBeat,
    boundBeats: AUDIO_LOOP_SONG_MAX_BEATS,
    fileDuration: (path) => {
      const wf = audioWaveforms.get(path);
      return wf && wf !== "loading" && wf !== "error" ? wf.durationSeconds : null;
    },
  };
  // All nodes in one undo step.
  function editSelectedAudio(edit: ClipEdit) {
    const edits = [...liveAudio].map(([nodeId, ids]) => ({
      nodeId,
      tracks: editClips(tracksOf(nodeId), ids, edit, audioEditContext),
      loopLengthBeats: byId.get(nodeId)?.data.audioLoopLengthBeats ?? 16,
    }));
    if (edits.length === 1) void setAudioLoopTracks(edits[0].nodeId, edits[0].tracks, edits[0].loopLengthBeats);
    else if (edits.length > 1) void commitArrangementAndAudioLoops(stored, edits);
  }
  // Audio Loop and Piano Roll content lives on nodes.
  let audioLoopEnd = 0;
  for (const lane of a.lanes)
    if (lane.kind === "audioLoop")
      audioLoopEnd = Math.max(audioLoopEnd, audioLoopContentEndBeats(byId.get(lane.nodeId)?.data.audioLoopTracks ?? []));
    else if (lane.kind === "pianoRoll")
      audioLoopEnd = Math.max(audioLoopEnd, pianoRollNotesEndBeats(byId.get(lane.nodeId)?.data.notes ?? []));
  // Fills the panel, so the grid never stops short.
  const fillBeats = Math.max(0, viewWidth - LABEL_WIDTH) / pxPerBeat;
  const contentBeats = Math.max(barCeil(a, Math.max(contentEndBeats(a), audioLoopEnd)) + TAIL_BEATS, fillBeats);
  const contentWidth = contentBeats * pxPerBeat;

  const commit = useCallback(
    (next: Arrangement) => {
      setDraft(null);
      if (next !== stored) void commitArrangement(next);
    },
    [commitArrangement, stored]
  );

  // Custom picker drags preview as a draft.
  function colorPicker(current: string | null, apply: (hex: string) => Arrangement): ArrangementColorPicker {
    return { current, onPick: (hex) => commit(apply(hex)), onPreview: (hex) => setDraft(apply(hex)) };
  }

  // Drop selections of deleted clips or markers.
  useEffect(() => {
    setSelectedClips((sel) => {
      const kept = sel.filter((r) => findLane(stored, r.lane)?.clips.some((c) => c.id === r.clipId));
      return kept.length === sel.length ? sel : kept;
    });
    if (selectedMarker !== null && !stored.markers.some((m) => m.id === selectedMarker)) setSelectedMarker(null);
    if (selectedTempoPoint && !stored.tempoPoints.some((p) => p.id === selectedTempoPoint)) setSelectedTempoPoint(null);
  }, [stored, selectedMarker, selectedTempoPoint]);

  // --- geometry ---
  const beatAtClientX = useCallback(
    (clientX: number) => {
      const inner = innerRef.current;
      if (!inner) return 0;
      return Math.max(0, (clientX - inner.getBoundingClientRect().left - LABEL_WIDTH) / pxPerBeat);
    },
    [pxPerBeat]
  );

  // --- lane info ---
  const lanes: LaneInfo[] = useMemo(
    () =>
      a.lanes.map((lane) => {
        const { nodeId } = lane;
        const node = byId.get(nodeId);
        const automation = lane.kind === "automation";
        const audioLoop = lane.kind === "audioLoop";
        const pianoRoll = lane.kind === "pianoRoll";
        const isMidi = !automation && node?.data.kind === "midiSwitch";
        const isMod = !automation && node?.data.kind === "modSwitch";
        const inputPorts = (node?.data.ports ?? []).filter((p) =>
          isMidi
            ? p.kind === "midi" && p.direction === "in" && p.id !== MIDI_TRIGGER_IN_PORT
            : isMod
              ? modInputPorts([p]).length > 0
              : p.kind === "audio" && p.direction === "in"
        );
        const inputs = inputPorts.map((p, index) => {
          const edge = edges.find((e) => e.data?.toNode === nodeId && e.data?.toPort === p.id);
          const from = edge ? byId.get(edge.data!.fromNode) : undefined;
          return { port: p.id, index, source: from ? from.data.name || unnamedNodeLabel(from) : null };
        });

        const path: string[] = [];
        let parent = node?.data.parentGroupId ?? 0;
        for (let guard = 0; parent && guard < 32; guard++) {
          const g = byId.get(parent);
          if (!g) break;
          path.unshift(g.data.name || "Group");
          parent = g.data.parentGroupId;
        }

        const modeParam = node?.data.params.find((p) => p.name === "Mode");
        const param = automation ? node?.data.params.find((p) => p.id === lane.paramId) : undefined;
        const format = paramFormatFor(node?.data.kind, param?.name ?? "");
        const lo = param?.rangeStart ?? 0;
        const hi = param?.rangeEnd ?? 1;
        const log = param?.logarithmic ?? false;
        return {
          key: laneKey(lane),
          automation,
          audioLoop,
          pianoRoll,
          nodeId,
          node,
          isMidi,
          label:
            node?.data.name ||
            (automation
              ? node ? unnamedNodeLabel(node) : "Node"
              : audioLoop
                ? "Audio Loop"
                : pianoRoll
                  ? "Piano Roll"
                  : isMidi
                    ? "MIDI Clips"
                    : "Audio Clips"),
          groupPath: path.join(" / "),
          height: laneHeight(lane),
          collapsed: lane.collapsed,
          colour: lane.colour,
          inputs: automation || audioLoop || pianoRoll ? [] : inputs,
          modeName: MODE_NAMES[Math.round(modeParam?.value ?? 0)] ?? "Manual",
          paramId: lane.paramId,
          paramName: param ? laneParamName(node, param.name) : `Param ${lane.paramId}`,
          steps: param?.stepped ? Math.round(hi - lo) : undefined,
          knobFraction: param ? valueToFraction(param.value, lo, hi, log) : 0.5,
          formatFraction: (f: number) => {
            const v = fractionToValue(f, lo, hi, log);
            return formatParamValue(format, param?.stepped ? Math.round(v) : v, lo);
          },
        };
      }),
    [a.lanes, byId, edges]
  );

  // --- playhead and Follow, imperative ---
  const redrawPlayhead = useLiveFrame([{ channel: "transport", key: "ppqPosition" }], () => {
    const ppq = liveStore.get("transport", "ppqPosition") ?? 0;
    const x = ppq * pxPerBeat;
    const transform = `translateX(${LABEL_WIDTH + x}px)`;
    const head = playheadRef.current;
    if (head) head.style.transform = transform;
    const headerHead = headerPlayheadRef.current;
    if (headerHead) headerHead.style.transform = transform;

    const scroller = scrollRef.current;
    if (follow && isPlaying && scroller) {
      const visible = scroller.clientWidth - LABEL_WIDTH;
      if (x < scroller.scrollLeft || x > scroller.scrollLeft + visible - 24) scroller.scrollLeft = Math.max(0, x - 24);
    }
  });

  useEffect(() => redrawPlayhead(), [pxPerBeat, redrawPlayhead]);

  // --- wheel: Ctrl zooms, Shift scrolls time ---
  const zoomAnchor = useRef<{ beat: number; cursorX: number } | null>(null);
  useEffect(() => {
    const anchor = zoomAnchor.current;
    const el = scrollRef.current;
    if (!anchor || !el) return;
    zoomAnchor.current = null;
    el.scrollLeft = anchor.beat * pxPerBeat - (anchor.cursorX - LABEL_WIDTH);
  }, [pxPerBeat]);

  useEffect(() => {
    const el = scrollRef.current;
    if (!el) return;
    // Non-passive: React onWheel cannot stop the page zoom.
    function onWheel(e: WheelEvent) {
      const scroller = scrollRef.current;
      if (!scroller) return;
      e.preventDefault();
      if (e.ctrlKey) {
        const cursorX = e.clientX - scroller.getBoundingClientRect().left;
        zoomAnchor.current = { beat: (scroller.scrollLeft + cursorX - LABEL_WIDTH) / pxPerBeat, cursorX };
        // Read fresh: ticks can land between renders.
        const before = useGraphStore.getState().arrangementZoom;
        setZoom(before * (e.deltaY < 0 ? ZOOM_STEP : 1 / ZOOM_STEP));
        // At a zoom limit nothing consumes the anchor.
        // Left set, it would yank a later scroll.
        if (useGraphStore.getState().arrangementZoom === before) zoomAnchor.current = null;
        return;
      }
      if (e.shiftKey) {
        // Chromium may already map Shift+wheel to deltaX.
        scroller.scrollLeft += e.deltaX !== 0 ? e.deltaX : e.deltaY;
        return;
      }
      scroller.scrollLeft += e.deltaX;
      scroller.scrollTop += e.deltaY;
    }
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => el.removeEventListener("wheel", onWheel);
  }, [pxPerBeat, setZoom]);

  function selectClipsOnly(refs: ClipRef[]) {
    setSelectedClips(refs);
    setAudioSelection(NO_AUDIO_SELECTION);
  }

  function clearSelection() {
    selectClipsOnly([]);
    setSelectedMarker(null);
    setSelectedTempoPoint(null);
  }

  // Selecting anything else drops the tempo point.
  // Delete must never remove a stale one.
  useEffect(() => {
    if (selectedClips.length > 0 || audioSelection.size > 0 || selectedMarker !== null) setSelectedTempoPoint(null);
  }, [selectedClips, audioSelection, selectedMarker]);

  // Keep the selection: this press may start a group drag.
  const activateAudioLoop = useCallback(() => setSelectedMarker(null), []);

  // An embed's own selection change replaces everything else.
  const selectInAudioLoop = useCallback((nodeId: number, update: (prev: Set<string>) => Set<string>) => {
    setSelectedClips((sel) => (sel.length === 0 ? sel : []));
    setSelectedMarker(null);
    setAudioSelection((prev) => {
      const ids = update(prev.get(nodeId) ?? NO_AUDIO_IDS);
      return ids.size === 0 ? NO_AUDIO_SELECTION : new Map([[nodeId, ids]]);
    });
  }, []);

  // Selected targets widen to the whole selection.
  function scopeOf(targets: ClipRef[]): Selection {
    return targets === selectedClips ? selection : { clips: targets, audio: NO_AUDIO_SELECTION };
  }

  function applyGroupEdit(edit: GroupEdit | null) {
    if (!edit) return;
    if (edit.tracks.size === 0) commit(edit.arrangement);
    else {
      setDraft(null);
      const edits = [...edit.tracks].map(([nodeId, tracks]) => ({
        nodeId,
        tracks,
        loopLengthBeats: byId.get(nodeId)?.data.audioLoopLengthBeats ?? 16,
      }));
      void commitArrangementAndAudioLoops(edit.arrangement, edits);
    }
    setSelectedMarker(null);
    setSelectedClips(edit.selection.clips);
    setAudioSelection(edit.selection.audio);
  }

  function duplicateSelected(targets: ClipRef[]) {
    const board = copyGroup(stored, scopeOf(targets), tracksOf);
    if (board) applyGroupEdit(pasteGroup(stored, board, tracksOf, board.start + board.span, secondsPerBeat));
  }

  function copySelected(targets: ClipRef[]) {
    const board = copyGroup(stored, scopeOf(targets), tracksOf);
    if (board) clipClipboard = board;
  }

  function deleteSelected(targets: ClipRef[]) {
    applyGroupEdit(deleteGroup(stored, scopeOf(targets), tracksOf));
  }

  // Pastes exactly at the playhead, even off grid.
  function pasteAtPlayhead() {
    if (!clipClipboard) return;
    applyGroupEdit(pasteGroup(stored, clipClipboard, tracksOf, liveStore.get("transport", "ppqPosition") ?? 0, secondsPerBeat));
  }

  // Lets an embed join the panel selection.
  function audioLoopSelectionProps(nodeId: number) {
    return {
      selectedIds: audioSelection.get(nodeId) ?? NO_AUDIO_IDS,
      onSelect: (update: (prev: Set<string>) => Set<string>) => selectInAudioLoop(nodeId, update),
      dragDeltaBeats: groupDragDelta,
      previewEdit: audioPreview,
      beginGroupDrag: (e: React.PointerEvent, clipId: string, startBeat: number) => {
        if (!isGroup || !liveAudio.get(nodeId)?.has(clipId)) return false;
        beginGroupDrag(e, startBeat, () => {
          setSelectedClips([]);
          setAudioSelection(new Map([[nodeId, new Set([clipId])]]));
        });
        return true;
      },
      groupAction: (action: "copy" | "delete" | "duplicate", ids: Set<string>) => {
        const held = liveAudio.get(nodeId);
        if (!isGroup || !held || ![...ids].every((id) => held.has(id))) return false;
        if (action === "copy") copySelected(selectedClips);
        else if (action === "delete") deleteSelected(selectedClips);
        else duplicateSelected(selectedClips);
        return true;
      },
      // Ctrl+V must paste this, not an older group copy.
      onOwnCopy: () => {
        if (clipClipboard?.audio.length) clipClipboard = null;
      },
    };
  }

  // Focus whoever can act on the whole selection.
  function focusSelection(sel: Selection) {
    const scroller = scrollRef.current;
    const nodeIds = [...sel.audio.keys()];
    const single = sel.clips.length === 0 && nodeIds.length === 1 ? nodeIds[0] : null;
    if (single === null) {
      scroller?.focus({ preventScroll: true });
      return;
    }
    scroller?.querySelector<HTMLElement>(`[data-audio-loop-node="${single}"]`)?.focus({ preventScroll: true });
  }

  // --- Ctrl+drag selects a zone, Ctrl+click toggles ---
  // Capture phase, so it wins over every lane kind.
  // On empty Audio Loop track space, plain drag selects too.
  function onTimelinePointerDownCapture(e: React.PointerEvent) {
    if (!fromTimeline(e)) return;
    const inner = innerRef.current;
    const pressed = e.target as Element;
    if (e.button !== 0 || !inner || pressed === e.currentTarget) return;
    const additive = e.ctrlKey || e.metaKey;
    const emptyAudioLane = pressed.classList.contains(AUDIO_TRACK_LANE);
    if (!additive && !emptyAudioLane) return;
    if (pressed.closest(NO_MARQUEE_FROM)) return;
    // Ctrl+drag in automation clips selects points instead.
    // A plain Ctrl+click returns through toggleClipFromCurve.
    if (additive && pressed.closest(AUTOMATION_CURVE)) return;
    e.stopPropagation();
    setSelectedMarker(null);

    const base: Selection = additive ? selection : { clips: [], audio: NO_AUDIO_SELECTION };
    let current = base;
    const box0 = inner.getBoundingClientRect();
    const startX = e.clientX - box0.left;
    const startY = e.clientY - box0.top;

    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const box = inner.getBoundingClientRect();
        const x = ev.clientX - box.left;
        const y = ev.clientY - box.top;
        const zone = { left: Math.min(startX, x), top: Math.min(startY, y), width: Math.abs(x - startX), height: Math.abs(y - startY) };
        setMarquee(zone);

        const hits: ClipHit[] = [];
        for (const el of inner.querySelectorAll(CLIP_ELEMENTS)) {
          const r = el.getBoundingClientRect();
          const clear =
            r.right - box.left < zone.left ||
            r.left - box.left > zone.left + zone.width ||
            r.bottom - box.top < zone.top ||
            r.top - box.top > zone.top + zone.height;
          const hit = clear ? null : clipHitOf(el);
          if (hit) hits.push(hit);
        }
        current = addToSelection(base, hits);
        setSelectedClips(current.clips);
        setAudioSelection(current.audio);
      },
      (dragged) => {
        setMarquee(null);
        if (!dragged && !additive) {
          clearSelection();
          return;
        }
        if (!dragged) {
          const hit = clipHitOf(pressed.closest(CLIP_ELEMENTS));
          if (!hit) return;
          current = toggleInSelection(base, hit);
          setSelectedClips(current.clips);
          setAudioSelection(current.audio);
        }
        focusSelection(current);
      }
    );
  }

  // The curve's Ctrl+click without drag lands here.
  function toggleClipFromCurve(ref: ClipRef) {
    const hit: ClipHit = { kind: "lane", ref };
    setSelectedMarker(null);
    const next = toggleInSelection(selection, hit);
    setSelectedClips(next.clips);
    setAudioSelection(next.audio);
    focusSelection(next);
  }

  // --- Shift marks deletes red, Alt previews cuts ---
  // The pointer lives in a ref: hover never re-renders.
  const [shiftHeld, setShiftHeld] = useState(false);
  const [altHeld, setAltHeld] = useState(false);
  const [splitHover, setSplitHover] = useState<{ lane: string; clipId: number; beat: number } | null>(null);
  const hoverRef = useRef<{ lane: string; clip: ArrangementClip; clientX: number; overPoint: boolean } | null>(null);
  const shiftRef = useRef(false);
  const altRef = useRef(false);

  function refreshSplitHover(alt: boolean) {
    const h = hoverRef.current;
    let next: { lane: string; clipId: number; beat: number } | null = null;
    if (alt && h && !h.overPoint) {
      const beat = grid.snap(beatAtClientX(h.clientX));
      if (beat > h.clip.start + 1e-9 && beat < h.clip.start + h.clip.length - 1e-9) next = { lane: h.lane, clipId: h.clip.id, beat };
    }
    setSplitHover((prev) =>
      prev === next || (prev && next && prev.lane === next.lane && prev.clipId === next.clipId && Math.abs(prev.beat - next.beat) < 1e-9)
        ? prev
        : next
    );
  }
  const refreshSplitHoverRef = useRef(refreshSplitHover);
  refreshSplitHoverRef.current = refreshSplitHover;

  function noteModifiers(shift: boolean, alt: boolean) {
    if (shiftRef.current !== shift) {
      shiftRef.current = shift;
      setShiftHeld(shift);
    }
    if (altRef.current !== alt) {
      altRef.current = alt;
      setAltHeld(alt);
    }
  }

  useEffect(() => {
    function onKey(e: KeyboardEvent) {
      if (e.key !== "Shift" && e.key !== "Alt") return;
      // A keyup's modifier flag is already off.
      const down = e.type === "keydown";
      noteModifiers(e.key === "Shift" ? down : e.shiftKey, e.key === "Alt" ? down : e.altKey);
      refreshSplitHoverRef.current(altRef.current);
    }
    function onBlur() {
      noteModifiers(false, false);
      setSplitHover(null);
    }
    // Shift+wheel moves the beat under a still pointer.
    function onScroll() {
      if (altRef.current) refreshSplitHoverRef.current(true);
    }
    const scroller = scrollRef.current;
    window.addEventListener("keydown", onKey);
    window.addEventListener("keyup", onKey);
    window.addEventListener("blur", onBlur);
    scroller?.addEventListener("scroll", onScroll, { passive: true });
    return () => {
      window.removeEventListener("keydown", onKey);
      window.removeEventListener("keyup", onKey);
      window.removeEventListener("blur", onBlur);
      scroller?.removeEventListener("scroll", onScroll);
    };
  }, []);

  function onClipPointerMove(e: React.PointerEvent, lane: string, clip: ArrangementClip) {
    hoverRef.current = { lane, clip, clientX: e.clientX, overPoint: (e.target as Element).closest(AUTOMATION_POINT) !== null };
    noteModifiers(e.shiftKey, e.altKey);
    // No split preview mid-drag.
    if (e.buttons !== 0) {
      setSplitHover(null);
      return;
    }
    refreshSplitHover(e.altKey);
  }

  function onClipPointerLeave() {
    hoverRef.current = null;
    setSplitHover(null);
  }

  // Drags a spread selection as one block, horizontally only.
  // `start0` is the pressed clip's start: it snaps.
  function beginGroupDrag(e: React.PointerEvent, start0: number, onClick: () => void) {
    let delta = 0;
    const changed = changeGuard();
    beginGesture(
      e,
      (dx) => {
        delta = clampGroupDelta(stored, selection, tracksOf, grid.snap(start0 + dx / pxPerBeat) - start0);
        if (!changed(delta)) return;
        setLifted(true);
        setDraft(moveClips(stored, selectedClips, delta));
        setGroupDragDelta(delta);
      },
      (dragged) => {
        setLifted(false);
        setGroupDragDelta(0);
        setDraft(null);
        if (!dragged) onClick();
        else if (delta !== 0) applyGroupEdit(moveGroup(stored, selection, tracksOf, delta, secondsPerBeat));
      }
    );
  }

  // --- keyboard: copy, paste, duplicate, delete ---
  // Ctrl+C/V never reach the canvas.
  // Spread selections and audio pastes are caught in capture.
  // So a focused embed cannot act on its part.
  // The portaled inspector's events bubble here: ignore them.
  function fromTimeline(e: React.SyntheticEvent): boolean {
    return scrollRef.current?.contains(e.target as Node) ?? false;
  }

  function onKeyDownCapture(e: React.KeyboardEvent) {
    if (renaming !== null || !fromTimeline(e) || isTextEntry(e.target)) return;
    const ctrl = e.ctrlKey || e.metaKey;
    const key = e.key.toLowerCase();
    const take = () => {
      e.preventDefault();
      e.stopPropagation();
    };
    if (ctrl && key === "v" && clipClipboard?.audio.length) {
      take();
      pasteAtPlayhead();
    } else if (isGroup && ctrl && key === "c") {
      take();
      copySelected(selectedClips);
    } else if (isGroup && ctrl && key === "x") {
      take();
      copySelected(selectedClips);
      deleteSelected(selectedClips);
    } else if (isGroup && ctrl && key === "d") {
      take();
      duplicateSelected(selectedClips);
    } else if (isGroup && (e.key === "Delete" || e.key === "Backspace")) {
      take();
      deleteSelected(selectedClips);
    }
  }

  function onKeyDown(e: React.KeyboardEvent) {
    if (renaming !== null || !fromTimeline(e) || isTextEntry(e.target)) return;
    const ctrl = e.ctrlKey || e.metaKey;
    const key = e.key.toLowerCase();
    if (ctrl && (key === "c" || key === "v")) {
      e.preventDefault();
      e.stopPropagation();
      if (key === "c") copySelected(selectedClips);
      else pasteAtPlayhead();
    } else if (ctrl && key === "x" && selectedClips.length > 0) {
      e.preventDefault();
      e.stopPropagation();
      copySelected(selectedClips);
      deleteSelected(selectedClips);
    } else if (
      e.key === "Escape" &&
      (selectedClips.length > 0 || audioSelection.size > 0 || selectedMarker !== null || selectedTempoPoint !== null)
    ) {
      e.preventDefault();
      e.stopPropagation();
      clearSelection();
    } else if ((e.key === "F2" || (ctrl && !e.shiftKey && key === "r")) && selectedClips.length === 1) {
      e.preventDefault();
      e.stopPropagation();
      setRenaming({ kind: "clip", lane: selectedClips[0].lane, id: selectedClips[0].clipId });
    } else if ((e.key === "F2" || (ctrl && !e.shiftKey && key === "r")) && selectedClips.length === 0 && selectedMarker !== null) {
      e.preventDefault();
      e.stopPropagation();
      setRenaming({ kind: "marker", id: selectedMarker });
    } else if (ctrl && key === "d" && selectedClips.length > 0) {
      e.preventDefault();
      e.stopPropagation();
      duplicateSelected(selectedClips);
    } else if (e.key === "Delete" || e.key === "Backspace") {
      e.preventDefault();
      e.stopPropagation();
      if (selectedClips.length > 0) {
        deleteSelected(selectedClips);
      } else if (selectedMarker !== null) {
        commit(deleteMarker(stored, selectedMarker));
        setSelectedMarker(null);
      } else if (selectedTempoPoint) {
        commit(deleteTempoPoint(stored, selectedTempoPoint));
        setSelectedTempoPoint(null);
      }
    }
  }

  // --- ruler ---
  function onRulerPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    const beat = grid.snap(beatAtClientX(e.clientX));
    void seekTransport(songOn ? Math.min(song, beat) : beat);
  }

  function onRulerContextMenu(e: React.MouseEvent) {
    e.preventDefault();
    const beat = Math.max(step, grid.snap(beatAtClientX(e.clientX)));
    const markerAt = grid.floor(beatAtClientX(e.clientX));
    setMenu({
      x: e.clientX,
      y: e.clientY,
      items: [
        { label: "Set song end here", detail: `bar ${barNumberAt(stored, beat)}`, onSelect: () => commit(setSongEnd(stored, beat)) },
        { label: "Clear song end", disabled: !songOn, onSelect: () => commit(setSongEnd(stored, 0)) },
        { label: "Add marker here", separatorBefore: true, disabled: !canAddMarker(stored, markerAt), onSelect: () => commit(addMarker(stored, markerAt)) },
      ],
    });
  }

  function onSongEndPointerDown(e: React.PointerEvent) {
    if (e.button !== 0) return;
    e.stopPropagation();
    let next = stored;
    const changed = changeGuard();
    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const beat = Math.max(step, grid.snap(beatAtClientX(ev.clientX)));
        if (!changed(beat)) return;
        next = setSongEnd(stored, beat);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else setDraft(null);
      }
    );
  }

  // --- loop bar ---
  function onLoopPointerDown(e: React.PointerEvent, part: "body" | "start" | "end") {
    if (e.button !== 0 || song <= 0) return;
    e.stopPropagation();
    const start0 = loop.start;
    const end0 = loop.end;
    let next = stored;
    const changed = changeGuard();

    beginGesture(
      e,
      (dx) => {
        // Edges snap to the grid, so they stay on bars.
        const moved = dx / pxPerBeat;
        let s = start0;
        let en = end0;
        if (part === "body") {
          const len = end0 - start0;
          s = Math.max(0, Math.min(song - len, grid.snap(start0 + moved)));
          en = s + len;
        } else if (part === "start") {
          s = Math.max(0, Math.min(end0 - grid.stepAt(end0 - step), grid.snap(start0 + moved)));
        } else {
          en = Math.min(song, Math.max(start0 + grid.stepAt(start0), grid.snap(end0 + moved)));
        }
        if (!changed(`${s}:${en}`)) return;
        next = setLoopRegion(stored, s, en);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else setDraft(null);
      }
    );
  }

  // --- markers ---
  function markerMenu(id: number, start: number, end: number, x: number, y: number) {
    const marker = stored.markers.find((m) => m.id === id);
    if (!marker) return;
    setMenu({
      x,
      y,
      items: [
        { label: "Rename", detail: "Ctrl+R", onSelect: () => setRenaming({ kind: "marker", id }) },
        { label: "Color", colorPicker: colorPicker(marker.colour, (c) => setMarkerColour(stored, id, c)) },
        { label: "Loop to next marker", disabled: !songOn, onSelect: () => commit(setLoopRegion(stored, start, end, true)) },
        { label: "Delete", detail: "Del", danger: true, separatorBefore: true, onSelect: () => commit(deleteMarker(stored, id)) },
      ],
    });
  }

  function onMarkerPointerDown(e: React.PointerEvent, id: number, start0: number) {
    if (e.button !== 0) return;
    e.stopPropagation();
    selectClipsOnly([]);
    setSelectedMarker(id);
    let next = stored;
    const changed = changeGuard();
    beginGesture(
      e,
      (dx) => {
        const start = Math.max(0, grid.snap(start0 + dx / pxPerBeat));
        if (!changed(start)) return;
        next = moveMarker(stored, id, start);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else setDraft(null);
      }
    );
  }

  function onMarkerRowContextMenu(e: React.MouseEvent) {
    e.preventDefault();
    const at = grid.floor(beatAtClientX(e.clientX));
    setMenu({
      x: e.clientX,
      y: e.clientY,
      items: [{ label: "Add marker here", disabled: !canAddMarker(stored, at), onSelect: () => commit(addMarker(stored, at)) }],
    });
  }

  // --- clips ---
  function valueLabel(info: LaneInfo, clip: ArrangementClip): string {
    if (clip.kind === "off") return "Off";
    if (clip.kind === "auto") return "Auto";
    const input = info.inputs.find((x) => x.port === clip.port);
    return `In ${(input?.index ?? 0) + 1}`;
  }

  function clipTitle(info: LaneInfo, clip: ArrangementClip): string {
    const bars = Math.round((barNumberAt(a, clipEnd(clip)) - barNumberAt(a, clip.start)) * 100) / 100;
    const span = `${bars} ${bars === 1 ? "bar" : "bars"}`;
    if (info.automation) {
      const first = clip.points[0]?.value ?? info.knobFraction;
      const last = clip.points[clip.points.length - 1]?.value ?? first;
      const range = first === last ? info.formatFraction(first) : `${info.formatFraction(first)} to ${info.formatFraction(last)}`;
      return `${clip.name ? clip.name + ": " : ""}${info.paramName} ${range}, ${span}. Double-click the curve to add a point.`;
    }
    const input = info.inputs.find((x) => x.port === clip.port);
    const value =
      clip.kind === "input"
        ? `In ${(input?.index ?? 0) + 1}${input?.source ? ` - ${input.source}` : ""}`
        : clip.kind === "off"
          ? "Off"
          : `Auto (${info.modeName})`;
    return `${clip.name ? clip.name + ": " : ""}${value}, ${span}`;
  }

  function targetsFor(ref: ClipRef): ClipRef[] {
    const inSelection = selectedClips.some((r) => clipRefKey(r) === clipRefKey(ref));
    if (!inSelection) selectClipsOnly([ref]);
    return inSelection ? selectedClips : [ref];
  }

  function pasteItem(): ArrangementMenuItem {
    return { label: "Paste at playhead", detail: "Ctrl+V", disabled: clipClipboard === null, onSelect: pasteAtPlayhead };
  }

  // Shared by every clip menu.
  function commonClipItems(info: LaneInfo, clip: ArrangementClip, targets: ClipRef[]): ArrangementMenuItem[] {
    return [
      { label: "Rename", detail: "Ctrl+R", separatorBefore: true, onSelect: () => setRenaming({ kind: "clip", lane: info.key, id: clip.id }) },
      {
        label: "Color",
        colorPicker: colorPicker(
          sharedColour(targets.map((r) => findLane(stored, r.lane)?.clips.find((c) => c.id === r.clipId)?.colour ?? "")),
          (c) => setClipsColour(stored, targets, c)
        ),
      },
      { label: "Loop this clip", disabled: !songOn, onSelect: () => commit(setLoopRegion(stored, clip.start, clipEnd(clip), true)) },
      { label: "Copy", detail: "Ctrl+C", separatorBefore: true, onSelect: () => copySelected(targets) },
      {
        label: "Cut",
        detail: "Ctrl+X",
        onSelect: () => {
          copySelected(targets);
          deleteSelected(targets);
        },
      },
      pasteItem(),
      { label: "Duplicate", detail: "Ctrl+D", onSelect: () => duplicateSelected(targets) },
      { label: "Delete", detail: "Del", danger: true, separatorBefore: true, onSelect: () => deleteSelected(targets) },
    ];
  }

  function clipMenu(info: LaneInfo, clip: ArrangementClip, x: number, y: number) {
    const ref = { lane: info.key, clipId: clip.id };
    setSelectedMarker(null);
    const targets = targetsFor(ref);

    if (info.automation) {
      const ref1 = { lane: info.key, clipId: clip.id };
      setMenu({
        x,
        y,
        items: [
          {
            label: "Flatten at knob value",
            detail: info.formatFraction(info.knobFraction),
            onSelect: () => commit(setClipPoints(stored, ref1, flatPoints(clip.length, info.knobFraction))),
          },
          { label: "Invert X", onSelect: () => commit(setClipPoints(stored, ref1, invertPointsX(clip.points, clip.length))) },
          { label: "Invert Y", onSelect: () => commit(setClipPoints(stored, ref1, invertPointsY(clip.points))) },
          ...commonClipItems(info, clip, targets),
        ],
      });
      return;
    }

    // Items list this lane's inputs.
    // Other lanes map by port id. Missing ports become Auto.
    const items: ArrangementMenuItem[] = [
      ...info.inputs.map((input) => ({
        label: `In ${input.index + 1}`,
        detail: input.source ?? "not connected",
        detailMuted: input.source === null,
        checked: targets.length === 1 && clip.kind === "input" && clip.port === input.port,
        onSelect: () => commit(setClipsValue(stored, targets, "input", input.port)),
      })),
      {
        label: "Off",
        separatorBefore: info.inputs.length > 0,
        checked: targets.length === 1 && clip.kind === "off",
        onSelect: () => commit(setClipsValue(stored, targets, "off", 0)),
      },
      {
        label: "Auto",
        detail: info.modeName,
        checked: targets.length === 1 && clip.kind === "auto",
        onSelect: () => commit(setClipsValue(stored, targets, "auto", 0)),
      },
      ...commonClipItems(info, clip, targets),
    ];
    setMenu({ x, y, items });
  }

  function onClipPointerDown(e: React.PointerEvent, info: LaneInfo, clip: ArrangementClip) {
    if (e.button !== 0) return;
    e.stopPropagation();
    setSelectedMarker(null);
    const ref = { lane: info.key, clipId: clip.id };

    const key = clipRefKey(ref);
    if (e.shiftKey) {
      // Shift+click on a selected clip deletes the selection.
      const inSelection = selectedClips.some((r) => clipRefKey(r) === key);
      deleteSelected(inSelection ? selectedClips : [ref]);
      return;
    }
    if (e.altKey) {
      // Alt+click splits at the snapped position.
      commit(splitClip(stored, info.key, clip.id, grid.snap(beatAtClientX(e.clientX))));
      return;
    }

    // A selected clip drags the whole selection.
    const inSelection = selectedClips.some((r) => clipRefKey(r) === key);
    if (inSelection && isGroup) {
      beginGroupDrag(e, clip.start, () => selectClipsOnly([ref]));
      return;
    }
    const group = inSelection ? selectedClips : [ref];
    if (!inSelection) selectClipsOnly(group);

    const start0 = clip.start;
    dragClips(
      e,
      group,
      // Alt ignores the grid.
      (dx, ev) => (ev.altKey ? start0 + dx / pxPerBeat : grid.snap(start0 + dx / pxPerBeat)) - start0,
      (delta) => moveClips(stored, group, delta),
      // A click narrows a multi-selection to this clip.
      () => {
        if (group.length > 1) setSelectedClips([ref]);
      }
    );
  }

  function onClipEdgePointerDown(e: React.PointerEvent, info: LaneInfo, clip: ArrangementClip, edge: "start" | "end") {
    if (e.button !== 0) return;
    // Shift+click deletes, edges included.
    if (e.shiftKey) {
      onClipPointerDown(e, info, clip);
      return;
    }
    e.stopPropagation();
    const lane = info.key;
    setSelectedMarker(null);
    const refs = [{ lane, clipId: clip.id }];
    selectClipsOnly(refs);
    dragClips(
      e,
      refs,
      (_dx, ev) => (ev.altKey ? beatAtClientX(ev.clientX) : grid.snap(beatAtClientX(ev.clientX))),
      (beat) => resizeClip(stored, lane, clip.id, edge, beat, step)
    );
  }

  // Move or resize. Overlaps are cut only on drop.
  // `edit` runs only when the snapped `target` changes.
  function dragClips(
    e: React.PointerEvent,
    refs: ClipRef[],
    target: (dx: number, ev: PointerEvent) => number,
    edit: (target: number) => Arrangement,
    onClick?: () => void
  ) {
    let next = stored;
    const changed = changeGuard();
    beginGesture(
      e,
      (dx, _dy, ev) => {
        const t = target(dx, ev);
        if (!changed(t)) return;
        next = edit(t);
        setLifted(true);
        setDraft(next);
      },
      (dragged) => {
        setLifted(false);
        if (dragged) commit(landClips(stored, next, refs));
        else {
          setDraft(null);
          onClick?.();
        }
      }
    );
  }

  // Drag on empty lane draws a clip in the gap.
  // Automation clips start flat at the knob value.
  function onLanePointerDown(e: React.PointerEvent, info: LaneInfo) {
    if (e.button !== 0) return;
    clearSelection();
    const lane = findLane(stored, info.key);
    const anchor = beatAtClientX(e.clientX);
    const gap = lane ? gapAt(lane, anchor) : null;
    if (!gap) return;
    let next = stored;
    let created: number | null = null;
    const changed = changeGuard();

    beginGesture(
      e,
      (_dx, _dy, ev) => {
        const b = beatAtClientX(ev.clientX);
        let s = grid.floor(Math.min(anchor, b));
        let en = grid.ceil(Math.max(anchor, b));
        if (en - s < grid.stepAt(s) - 1e-6) en = s + grid.stepAt(s);
        s = Math.max(gap.start, s);
        en = Math.min(gap.end, en);
        if (!changed(`${s}:${en}`)) return;
        const res = addClip(stored, info.key, s, en, info.knobFraction);
        next = res.next;
        created = res.clipId;
        setDraft(res.clipId !== null ? next : null);
      },
      (dragged) => {
        if (dragged && created !== null) {
          commit(next);
          setSelectedClips([{ lane: info.key, clipId: created }]);
        } else {
          setDraft(null);
        }
      }
    );
  }

  // Double-click: a one bar clip.
  function onLaneDoubleClick(e: React.MouseEvent, info: LaneInfo) {
    const lane = findLane(stored, info.key);
    const beat = beatAtClientX(e.clientX);
    const gap = lane ? gapAt(lane, beat) : null;
    if (!gap) return;
    const bar = barAt(stored, beat);
    const s = Math.max(gap.start, bar.start);
    const en = Math.min(gap.end, bar.start + bar.beats);
    const res = addClip(stored, info.key, s, en, info.knobFraction);
    if (res.clipId === null) return;
    commit(res.next);
    setSelectedClips([{ lane: info.key, clipId: res.clipId }]);
  }

  function onLaneLabelPointerDown(e: React.PointerEvent, laneIndex: number, nodeId: number) {
    if (e.button !== 0) return;
    // Lane heights differ: use the layout at press time.
    const heights = stored.lanes.map((l) => laneDrawnHeight(l, byId.get(l.nodeId)?.data.audioLoopTracks?.length ?? 0));
    const tops: number[] = [];
    let top = 0;
    for (const h of heights) {
      tops.push(top);
      top += h;
    }
    const pressY = tops[laneIndex] + (e.clientY - (e.currentTarget as HTMLElement).getBoundingClientRect().top);
    let next = stored;
    const changed = changeGuard();

    beginGesture(
      e,
      (_dx, dy) => {
        const y = pressY + dy;
        let to = 0;
        while (to < heights.length - 1 && y >= tops[to] + heights[to]) to++;
        if (!changed(to)) return;
        next = moveLane(stored, laneIndex, to);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else {
          setDraft(null);
          revealNodeInGraph(nodeId);   // a click reveals the node
        }
      }
    );
  }
  // Dragging a collapsed lane's edge expands it.
  function onLaneResizePointerDown(e: React.PointerEvent, info: LaneInfo) {
    if (e.button !== 0) return;
    e.stopPropagation();
    const start = info.collapsed ? LANE_MIN_HEIGHT : info.height;
    // Audio Loop height is per track: split the drag.
    const rows = info.audioLoop ? Math.max(1, info.node?.data.audioLoopTracks?.length ?? 1) : 1;
    let next = stored;
    const changed = changeGuard();
    beginGesture(
      e,
      (_dx, dy) => {
        // Key on the rounded, clamped height it stores.
        const height = Math.round(Math.max(LANE_MIN_HEIGHT, Math.min(LANE_MAX_HEIGHT, start + dy / rows)));
        if (!changed(height)) return;
        next = setLaneHeight(stored, info.key, height);
        setDraft(next);
      },
      (dragged) => {
        if (dragged) commit(next);
        else setDraft(null);
      }
    );
  }

  const detached = new Set(live.detachedNodeIds);
  const detachedAutomation = new Set(live.detachedAutomation);
  // Automation record: writing lanes and lane-less takes.
  const recordingKeys = new Set(recordingLanes.map((r) => r.lane));
  const provisionalLanes = recordingLanes.filter((r) => r.provisional);

  return (
    <div
      ref={scrollRef}
      className={`arrangement-timeline${shiftHeld ? " arrangement-timeline--shift" : ""}${altHeld ? " arrangement-timeline--alt" : ""}`}
      tabIndex={0}
      onKeyDownCapture={onKeyDownCapture}
      onKeyDown={onKeyDown}
      // Capture first, so the pressed embed still ends active.
      onPointerDownCapture={onTimelinePointerDownCapture}
    >
      <div ref={innerRef} className="arrangement-timeline__inner" style={{ width: LABEL_WIDTH + contentWidth }}>
        {/* First in the DOM: every lane paints over it. */}
        <TimeGrid meter={a} pxPerBeat={pxPerBeat} contentBeats={contentBeats} left={LABEL_WIDTH} />

        {/* Pinned header, with its own playhead. */}
        <div className="arrangement-timeline__header">
        {/* Loop region bar. */}
        <div className="arrangement-timeline__row arrangement-timeline__row--loop">
          <div className="arrangement-timeline__label arrangement-timeline__label--blank" />
          <div className="arrangement-loop">
            {songOn && (
              <div
                className={`arrangement-loop__region ${a.loopEnabled ? "arrangement-loop__region--on" : ""}`}
                style={{ transform: `translateX(${loop.start * pxPerBeat}px)`, width: (loop.end - loop.start) * pxPerBeat }}
                onPointerDown={(e) => onLoopPointerDown(e, "body")}
                title="Loop region: drag to move, drag an edge to resize"
              >
                <div className="arrangement-loop__edge arrangement-loop__edge--start" onPointerDown={(e) => onLoopPointerDown(e, "start")} />
                <div className="arrangement-loop__edge arrangement-loop__edge--end" onPointerDown={(e) => onLoopPointerDown(e, "end")} />
              </div>
            )}
          </div>
        </div>

        {/* Ruler. */}
        <div className="arrangement-timeline__row arrangement-timeline__row--ruler">
          <div className="arrangement-timeline__label arrangement-timeline__label--blank" />
          <div
            className="arrangement-ruler"
            onPointerDown={onRulerPointerDown}
            onContextMenu={onRulerContextMenu}
            title="Click to move the playhead. Right-click to set the song end or add a marker."
          >
            <RulerTicks meter={a} tempoMap={tempoMap} pxPerBeat={pxPerBeat} contentBeats={contentBeats} />
            {songOn && (
              <div
                className="arrangement-ruler__song-end"
                style={{ left: song * pxPerBeat }}
                onPointerDown={onSongEndPointerDown}
                title={`Song end, bar ${barNumberAt(a, song)} (${formatClock(tempoMap.secondsAt(song))}): drag to move`}
              >
                <span className="arrangement-ruler__song-end-flag">End</span>
              </div>
            )}
          </div>
        </div>

        {/* Marker row. */}
        <div className="arrangement-timeline__row arrangement-timeline__row--markers">
          <div className="arrangement-timeline__label">Markers</div>
          <div
            className="arrangement-markers"
            onPointerDown={(e) => {
              if (e.button === 0) clearSelection();
            }}
            onDoubleClick={(e) => {
              const at = grid.floor(beatAtClientX(e.clientX));
              if (canAddMarker(stored, at)) commit(addMarker(stored, at));
            }}
            onContextMenu={onMarkerRowContextMenu}
          >
            {spans.length === 0 && <span className="arrangement-timeline__hint">Double-click to add a marker.</span>}
            {spans.map(({ marker, start, end }, i) => (
              <div
                key={marker.id}
                className={`arrangement-marker ${i === spans.length - 1 ? "arrangement-marker--last" : ""} ${
                  selectedMarker === marker.id ? "arrangement-marker--selected" : ""
                }`}
                style={{
                  left: start * pxPerBeat,
                  width: Math.max(4, (end - start) * pxPerBeat),
                  ...cssVars({ "--arrangement-item-color": marker.colour }),
                }}
                onPointerDown={(e) => onMarkerPointerDown(e, marker.id, marker.start)}
                onContextMenu={(e) => {
                  e.preventDefault();
                  e.stopPropagation();
                  selectClipsOnly([]);
                  setSelectedMarker(marker.id);
                  markerMenu(marker.id, start, Math.min(end, song), e.clientX, e.clientY);
                }}
                title={`${marker.name}: drag to move, double-click to add a marker, right-click to loop to the next marker`}
              >
                {renaming?.kind === "marker" && renaming.id === marker.id ? (
                  <RenameInput
                    className="field-input arrangement-rename"
                    initial={marker.name}
                    onDone={(value) => {
                      if (value !== null) commit(renameMarker(stored, marker.id, value));
                      setRenaming(null);
                    }}
                  />
                ) : (
                  <span className="arrangement-marker__name">{marker.name}</span>
                )}
              </div>
            ))}
          </div>
        </div>

        {/* Time signature and tempo rows. */}
        {a.meterRowShown && <MeterRow
          arrangement={a}
          stored={stored}
          pxPerBeat={pxPerBeat}
          contentBeats={contentBeats}
          beatAtClientX={beatAtClientX}
          setDraft={setDraft}
          commit={commit}
          openMenu={(x, y, items) => setMenu({ x, y, items })}
        />}
        {a.tempoLaneShown && <TempoLaneRow
          arrangement={a}
          stored={stored}
          tempo={tempo}
          tempoMap={tempoMap}
          active={songOn && !liveMode}
          pxPerBeat={pxPerBeat}
          contentWidth={contentWidth}
          grid={grid}
          beatAtClientX={beatAtClientX}
          selectedId={selectedTempoPoint}
          onSelect={(id) => {
            if (id !== null) {
              selectClipsOnly([]);
              setSelectedMarker(null);
            }
            setSelectedTempoPoint(id);
          }}
          setDraft={setDraft}
          commit={commit}
          setTempo={(bpm) => void setTempo(bpm)}
          openMenu={(x, y, items) => setMenu({ x, y, items })}
        />}

        <div ref={headerPlayheadRef} className="arrangement-timeline__playhead arrangement-timeline__playhead--header" />
        </div>

        {/* Lanes. */}
        {lanes.map((info, laneIndex) => {
          if (info.pianoRoll) {
            return (
              <PianoRollLane
                key={info.key}
                node={info.node}
                nodeId={info.nodeId}
                label={info.label}
                groupPath={info.groupPath}
                colour={info.colour}
                collapsed={info.collapsed}
                height={info.height}
                pxPerBeat={pxPerBeat}
                grid={grid}
                onLabelPointerDown={(e) => onLaneLabelPointerDown(e, laneIndex, info.nodeId)}
                onResizePointerDown={(e) => onLaneResizePointerDown(e, info)}
                onToggleCollapsed={() => commit(setLaneCollapsed(stored, info.key, !info.collapsed))}
                onContextMenu={(e) => {
                  e.preventDefault();
                  e.stopPropagation();
                  setMenu({
                    x: e.clientX,
                    y: e.clientY,
                    items: [
                      { label: "Open in Piano Roll Editor", onSelect: () => openNodeEditor(info.nodeId, "pianoroll") },
                      {
                        label: "Color",
                        separatorBefore: true,
                        colorPicker: colorPicker(info.colour, (c) => setLaneColour(stored, info.key, c)),
                      },
                      {
                        label: "Remove from Arrangement",
                        danger: true,
                        onSelect: () => void setNodeInArrangement([info.nodeId], false),
                      },
                    ],
                  });
                }}
              />
            );
          }
          if (info.audioLoop) {
            return (
              <AudioLoopLane
                key={info.key}
                node={info.node}
                nodeId={info.nodeId}
                label={info.label}
                groupPath={info.groupPath}
                colour={info.colour}
                collapsed={info.collapsed}
                trackHeight={info.height}
                labelWidth={LABEL_WIDTH}
                pxPerBeat={pxPerBeat}
                gridBeats={step}
                viewBeats={contentBeats}
                onActivate={activateAudioLoop}
                selection={audioLoopSelectionProps(info.nodeId)}
                onLabelPointerDown={(e) => onLaneLabelPointerDown(e, laneIndex, info.nodeId)}
                onResizePointerDown={(e) => onLaneResizePointerDown(e, info)}
                onToggleCollapsed={() => commit(setLaneCollapsed(stored, info.key, !info.collapsed))}
                onAddTrack={() => void addAudioLoopTrack(info.nodeId)}
                onLabelContextMenu={(e) => {
                  e.preventDefault();
                  setMenu({
                    x: e.clientX,
                    y: e.clientY,
                    items: [
                      { label: "Open in Audio Loop Editor", onSelect: () => openNodeEditor(info.nodeId, "audioLoop") },
                      { label: "Add Track", onSelect: () => void addAudioLoopTrack(info.nodeId) },
                      {
                        label: "Color",
                        separatorBefore: true,
                        colorPicker: colorPicker(info.colour, (c) => setLaneColour(stored, info.key, c)),
                      },
                      {
                        label: "Remove from Arrangement",
                        danger: true,
                        onSelect: () => void setNodeInArrangement([info.nodeId], false),
                      },
                    ],
                  });
                }}
              />
            );
          }
          const isDetached = info.automation ? detachedAutomation.has(info.key) : detached.has(info.nodeId);
          const current = live.currentSegment[info.key];
          const clips = findLane(a, info.key)?.clips ?? [];
          const tagColor = info.automation ? PORT_COLORS.control : info.isMidi ? PORT_COLORS.midi : PORT_COLORS.audio;
          const fullName = `${info.groupPath ? info.groupPath + " / " : ""}${info.label}${info.automation ? " / " + info.paramName : ""}`;
          return (
            <div
              key={info.key}
              className={`arrangement-timeline__row arrangement-lane ${info.automation ? "arrangement-lane--automation" : ""} ${
                isDetached ? "arrangement-lane--detached" : ""
              } ${info.collapsed ? "arrangement-lane--collapsed" : ""}`}
              style={{ height: info.height }}
            >
              <div
                className="arrangement-timeline__label arrangement-lane__label"
                style={cssVars({ "--arrangement-lane-color": info.colour })}
                onPointerDown={(e) => onLaneLabelPointerDown(e, laneIndex, info.nodeId)}
                onContextMenu={(e) => {
                  e.preventDefault();
                  setMenu({
                    x: e.clientX,
                    y: e.clientY,
                    items: [
                      { label: "Color", colorPicker: colorPicker(info.colour, (c) => setLaneColour(stored, info.key, c)) },
                      {
                        label: "Remove from Arrangement",
                        danger: true,
                        onSelect: () =>
                          void (info.automation
                            ? setParamInArrangement(info.nodeId, info.paramId, false)
                            : setNodeInArrangement([info.nodeId], false)),
                      },
                    ],
                  });
                }}
                title={`${fullName}: click to select, drag to reorder`}
              >
                <button
                  type="button"
                  className="arrangement-lane__collapse"
                  onPointerDown={(e) => e.stopPropagation()}
                  onClick={() => commit(setLaneCollapsed(stored, info.key, !info.collapsed))}
                  title={info.collapsed ? "Expand the lane" : "Collapse the lane"}
                >
                  <svg
                    width="8"
                    height="8"
                    viewBox="0 0 8 8"
                    className={`arrangement-lane__chevron ${info.collapsed ? "arrangement-lane__chevron--collapsed" : ""}`}
                  >
                    <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
                  </svg>
                </button>
                <span className="arrangement-lane__tag" style={{ color: tagColor }}>
                  {info.automation ? "~" : info.isMidi ? "M" : "A"}
                </span>
                <span className="arrangement-lane__name">
                  {info.groupPath && <span className="arrangement-lane__path">{info.groupPath} / </span>}
                  {info.label}
                  {info.automation && <span className="arrangement-lane__param">{info.paramName}</span>}
                </span>
                {recordingKeys.has(info.key) ? (
                  <span className="arrangement-lane__rec chip-button" title="Recording: this lane's take is writing">
                    REC
                  </span>
                ) : isDetached && (
                  <>
                    <span className="arrangement-lane__live chip-button chip-button--selected">LIVE</span>
                    <button
                      type="button"
                      className="arrangement-lane__resume chip-button chip-button--neutral"
                      onPointerDown={(e) => e.stopPropagation()}
                      onClick={() => void (info.automation ? resumeAutomationLane(info.nodeId, info.paramId) : resumeLane(info.nodeId))}
                      title="Follow the arrangement again"
                    >
                      Resume
                    </button>
                  </>
                )}
                <div
                  className="arrangement-lane__resize"
                  onPointerDown={(e) => onLaneResizePointerDown(e, info)}
                  title="Drag to resize the lane"
                />
              </div>
              <div
                className="arrangement-lane__cells"
                onPointerDown={(e) => onLanePointerDown(e, info)}
                onDoubleClick={(e) => onLaneDoubleClick(e, info)}
                onContextMenu={(e) => {
                  e.preventDefault();
                  setMenu({ x: e.clientX, y: e.clientY, items: [pasteItem()] });
                }}
                title={
                  info.automation
                    ? "Drag to draw an automation clip, double-click for a one-bar clip, Ctrl+drag to select. The knob keeps its own value between clips."
                    : "Drag to draw a clip, double-click for a one-bar clip, Ctrl+drag to select. The switch is Off between clips."
                }
              >
                {clips.map((clip) => {
                  const ref = { lane: info.key, clipId: clip.id };
                  const key = clipRefKey(ref);
                  const isCurrent = isPlaying && current === clip.id;
                  const isSelected = selectedClips.some((r) => clipRefKey(r) === key);
                  const isRenaming = renaming?.kind === "clip" && renaming.lane === info.key && renaming.id === clip.id;
                  const widthPx = Math.max(CLIP_MIN_PX, clip.length * pxPerBeat);
                  const narrow = widthPx < CLIP_LABEL_MIN_PX;
                  return (
                    <div
                      key={clip.id}
                      data-arrangement-lane={info.key}
                      data-arrangement-clip={clip.id}
                      className={`arrangement-clip ${info.automation ? "arrangement-clip--automation" : `arrangement-clip--${clip.kind}`} ${
                        isCurrent ? "arrangement-clip--current" : ""
                      } ${isSelected ? "arrangement-clip--selected" : ""} ${isSelected && lifted ? "arrangement-clip--lifted" : ""} ${
                        songOn && clip.start >= song ? "arrangement-clip--past-end" : ""
                      } ${narrow ? "arrangement-clip--narrow" : ""}`}
                      style={{
                        left: clip.start * pxPerBeat,
                        width: widthPx,
                        ...cssVars({ "--arrangement-item-color": clip.colour }),
                      }}
                      onPointerDown={(e) => onClipPointerDown(e, info, clip)}
                      onPointerMove={(e) => onClipPointerMove(e, info.key, clip)}
                      onPointerLeave={onClipPointerLeave}
                      onDoubleClick={(e) => {
                        e.stopPropagation();
                        // Double-click adds a point on automation clips.
                        if (!info.automation) setRenaming({ kind: "clip", lane: info.key, id: clip.id });
                      }}
                      onContextMenu={(e) => {
                        e.preventDefault();
                        e.stopPropagation();
                        clipMenu(info, clip, e.clientX, e.clientY);
                      }}
                      title={clipTitle(info, clip)}
                    >
                      {info.automation && (
                        <AutomationClipCurve
                          clip={clip}
                          pxPerBeat={pxPerBeat}
                          height={Math.max(1, info.height - CLIP_INSETS_PX)}
                          snapOffset={(offset) => grid.snapFine(clip.start + offset, 4) - clip.start}
                          paintGridBeats={step / 4}
                          paintActive={paint}
                          formatValue={info.formatFraction}
                          steps={info.steps}
                          onPreview={(points) => setDraft(setClipPoints(stored, ref, points))}
                          onCommit={(points) => commit(setClipPoints(stored, ref, points))}
                          onCancel={() => setDraft(null)}
                          onCtrlClick={() => toggleClipFromCurve(ref)}
                          onAltClick={(clientX) => commit(splitClip(stored, info.key, clip.id, grid.snap(beatAtClientX(clientX))))}
                        />
                      )}
                      {splitHover && splitHover.lane === info.key && splitHover.clipId === clip.id && (
                        <div
                          className="arrangement-clip__split-cursor"
                          style={{ left: (splitHover.beat - clip.start) * pxPerBeat - 1 }}
                        />
                      )}
                      {isRenaming ? (
                        <RenameInput
                          className="field-input arrangement-rename"
                          initial={clip.name}
                          onDone={(value) => {
                            if (value !== null) commit(renameClip(stored, ref, value));
                            setRenaming(null);
                          }}
                        />
                      ) : narrow ? null : info.automation ? (
                        clip.name && <span className="arrangement-clip__name arrangement-clip__name--overlay">{clip.name}</span>
                      ) : (
                        <>
                          {clip.name && <span className="arrangement-clip__name">{clip.name}</span>}
                          <span className="arrangement-clip__value">{valueLabel(info, clip)}</span>
                          {clip.kind === "auto" && <span className="arrangement-clip__mode">{info.modeName}</span>}
                        </>
                      )}
                      <div
                        className="arrangement-clip__edge arrangement-clip__edge--start"
                        onPointerDown={(e) => onClipEdgePointerDown(e, info, clip, "start")}
                      />
                      <div
                        className="arrangement-clip__edge arrangement-clip__edge--end"
                        onPointerDown={(e) => onClipEdgePointerDown(e, info, clip, "end")}
                      />
                    </div>
                  );
                })}
                {recordingKeys.has(info.key) && (
                  <RecordingTakeOverlay
                    laneKey={info.key}
                    pxPerBeat={pxPerBeat}
                    height={Math.max(1, info.height - CLIP_INSETS_PX)}
                  />
                )}
              </div>
            </div>
          );
        })}
        {provisionalLanes.map((r) => {
          const [nodeText, paramText] = r.lane.split(":");
          const node = byId.get(Number(nodeText));
          const param = paramText !== undefined ? node?.data.params.find((p) => p.id === Number(paramText)) : undefined;
          const label =
            node?.data.name ||
            (r.kind === "automation"
              ? node ? unnamedNodeLabel(node) : "Node"
              : node?.data.kind === "midiSwitch"
                ? "MIDI Clips"
                : node?.data.kind === "modSwitch"
                  ? "Mod Clips"
                  : "Audio Clips");
          return (
            <ProvisionalLaneRow
              key={`rec:${r.lane}`}
              laneKey={r.lane}
              kind={r.kind}
              label={label}
              detail={r.kind === "automation" ? param?.name ?? "" : ""}
              pxPerBeat={pxPerBeat}
            />
          );
        })}
        {lanes.length === 0 && provisionalLanes.length === 0 && (
          <div className="arrangement-timeline__row arrangement-lane arrangement-lane--empty">
            <div className="arrangement-timeline__label arrangement-timeline__label--blank" />
            <span className="arrangement-timeline__hint">Right-click a MIDI or Audio Clips node, an Audio Loop, a Piano Roll, any knob, or the toolbar's BPM field, and pick Add to Arrangement. Settings &gt; General shows the time signature row.</span>
          </div>
        )}

        {/* Keeps the label column opaque below the lanes. */}
        <div className="arrangement-timeline__row arrangement-timeline__row--fill">
          <div className="arrangement-timeline__label arrangement-timeline__label--blank arrangement-timeline__label--fill" />
        </div>

        {/* Dims past the song end: never plays. */}
        {songOn && (
          <div
            className="arrangement-timeline__after-end"
            style={{ top: LOOP_ROW_PX + RULER_ROW_PX, left: LABEL_WIDTH + song * pxPerBeat }}
          />
        )}

        <div ref={playheadRef} className="arrangement-timeline__playhead" />

        {marquee && <div className="arrangement-timeline__marquee" style={marquee} />}
      </div>

      {menu && <ArrangementMenu x={menu.x} y={menu.y} items={menu.items} onClose={() => setMenu(null)} />}
      {inspectorSlot &&
        selectedAudioClips.length > 0 &&
        createPortal(
          <AudioLoopClipInspector clips={selectedAudioClips} onEdit={editSelectedAudio} onPreview={(edit) => setAudioPreview(() => edit)} variant="header" />,
          inspectorSlot
        )}
    </div>
  );
}
