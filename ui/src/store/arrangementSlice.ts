// Arrangement timeline: data, view, lanes, live mode, record arming.

import * as bridge from "@/bridge";
import {
  EMPTY_ARRANGEMENT,
  type Arrangement,
  type ArrangementLiveEvent,
  type AudioLoopTrackDescriptor,
} from "@/types";
import {
  ARRANGEMENT_ZOOM_MIN,
  ARRANGEMENT_ZOOM_MAX,
} from "./constants";
import type { StoreSet, StoreGet } from "./storeTypes";

// Resize and zoom fire rapidly. Save after the gesture settles.
const ARRANGEMENT_VIEW_SAVE_DELAY_MS = 300;
// The record's height and fullscreen belong to the whole dock.
let arrangementViewSaveTimer: ReturnType<typeof setTimeout> | undefined;
export function saveArrangementViewSoon(get: StoreGet) {
  clearTimeout(arrangementViewSaveTimer);
  arrangementViewSaveTimer = setTimeout(() => {
    const s = get();
    void bridge.setArrangementView({
      height: s.dockHeight,
      zoom: s.arrangementZoom,
      fullscreen: s.isDockFullscreen,
    });
  }, ARRANGEMENT_VIEW_SAVE_DELAY_MS);
}

export interface ArrangementSlice {
  // `arrangement` is server-authoritative: apply what the bridge returns.
  // `arrangementLive` is a rare push, so not in liveStore.
  arrangement: Arrangement;
  arrangementLive: ArrangementLiveEvent;
  // Zoom lives here: switching dock tabs unmounts the panel.
  arrangementZoom: number;
  setArrangementZoom: (zoom: number) => void;
  fetchArrangementView: () => Promise<void>;
  fetchArrangement: () => Promise<void>;
  // False when the backend refused the edit. Sets lastError.
  commitArrangement: (next: Arrangement) => Promise<boolean>;
  commitArrangementAndAudioLoops: (
    next: Arrangement,
    edits: { nodeId: number; tracks: AudioLoopTrackDescriptor[]; loopLengthBeats: number }[]
  ) => Promise<boolean>;
  seekTransport: (ppq: number) => Promise<void>;
  resumeArrangementLane: (nodeId: number) => Promise<void>;
  setNodeInArrangement: (nodeIds: number[], inArrangement: boolean) => Promise<void>;
  // Automation lanes: a knob's "Add to Arrangement".
  setParamInArrangement: (nodeId: number, paramId: number, inArrangement: boolean) => Promise<void>;
  resumeAutomationLane: (nodeId: number, paramId: number) => Promise<void>;
  // `recordArmed` is session state only.
  // Live take points use liveStore, never React state.
  recordArmed: boolean;
  recordingLanes: { lane: string; kind: "automation" | "switch"; provisional: boolean }[];
  toggleRecord: () => Promise<void>;
  // The Live switch: plays as if the arrangement were empty.
  // Not the `arrangementLive` push. Project-saved, no undo.
  arrangementLiveMode: boolean;
  toggleArrangementLiveMode: () => Promise<void>;
}

export const createArrangementSlice = (set: StoreSet, get: StoreGet): ArrangementSlice => ({
  arrangement: EMPTY_ARRANGEMENT,
  arrangementLive: { detachedNodeIds: [], detachedAutomation: [], currentSegment: {} },
  recordArmed: false,
  recordingLanes: [],
  arrangementLiveMode: false,
  arrangementZoom: 1,
  setArrangementZoom: (zoom) => {
    set({ arrangementZoom: Math.min(ARRANGEMENT_ZOOM_MAX, Math.max(ARRANGEMENT_ZOOM_MIN, zoom)) });
    saveArrangementViewSoon(get);
  },
  fetchArrangementView: async () => {
    const view = await bridge.getArrangementView();
    set({ dockHeight: view.height, arrangementZoom: view.zoom, isDockFullscreen: view.fullscreen });
  },

  fetchArrangement: async () => {
    const result = await bridge.getArrangement();
    // Replace only on real change, avoiding panel re-renders.
    if (result && JSON.stringify(result.arrangement) !== JSON.stringify(get().arrangement))
      set({ arrangement: result.arrangement });
    if (result && result.live !== undefined && result.live !== get().arrangementLiveMode)
      set({ arrangementLiveMode: result.live });
  },

  commitArrangement: async (next) => {
    const result = await bridge.setArrangement(next);
    if (!result) return false;
    set({ arrangement: result.arrangement });
    if (!result.ok) {
      set({ lastError: "That arrangement edit would make a lane too long to play back, so it was not applied." });
      return false;
    }
    void get().syncState();
    return true;
  },

  // One undo step. syncState() reverts the patch on refusal.
  commitArrangementAndAudioLoops: async (next, edits) => {
    set((s) => ({
      nodes: s.nodes.map((n) => {
        const edit = edits.find((e) => e.nodeId === Number(n.id));
        return edit ? { ...n, data: { ...n.data, audioLoopTracks: edit.tracks } } : n;
      }),
    }));
    const result = await bridge.setArrangementAndAudioLoops(next, edits);
    if (result) set({ arrangement: result.arrangement });
    if (result && !result.ok)
      set({ lastError: "That arrangement edit would make a lane too long to play back, so it was not applied." });
    await get().syncState();
    return !!result?.ok;
  },

  seekTransport: async (ppq) => {
    await bridge.seekTransport(Math.max(0, ppq));
  },

  resumeArrangementLane: async (nodeId) => {
    await bridge.resumeArrangementLane(nodeId);
  },

  setNodeInArrangement: async (nodeIds, inArrangement) => {
    for (const nodeId of nodeIds) {
      const result = await bridge.setNodeInArrangement(nodeId, inArrangement);
      if (result) set({ arrangement: result.arrangement });
    }
    void get().syncState();
  },

  setParamInArrangement: async (nodeId, paramId, inArrangement) => {
    const result = await bridge.setParamInArrangement(nodeId, paramId, inArrangement);
    if (!result) return;
    set({ arrangement: result.arrangement });
    if (!result.ok && inArrangement) set({ lastError: "This knob could not get an automation lane (lane limit reached?)." });
    void get().syncState();
  },

  resumeAutomationLane: async (nodeId, paramId) => {
    await bridge.resumeAutomationLane(nodeId, paramId);
  },

  toggleRecord: async () => {
    const next = !get().recordArmed;
    set({ recordArmed: next });
    const result = await bridge.setArrangementRecord(next);
    if (result) set({ recordArmed: result.armed, arrangementLiveMode: result.live });
  },

  toggleArrangementLiveMode: async () => {
    const next = !get().arrangementLiveMode;
    set({ arrangementLiveMode: next });
    const result = await bridge.setArrangementLive(next);
    if (result) set({ arrangementLiveMode: result.live, recordArmed: result.armed });
  },
});
