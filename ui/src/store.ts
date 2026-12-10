/**
 * Server-authoritative graph store. C++ is the truth.
 *
 * DESIGN NOTE: pull after mutate.
 * Plugin changes arrive by push and patch only their fields.
 * Refetching at 30Hz would be wasteful churn.
 * Node drags stay local until drag stop.
 *
 * This file only composes the slices under store/.
 */
import { create } from "zustand";
import { useStoreWithEqualityFn } from "zustand/traditional";
import type { GraphStore, LoomNode } from "./store/storeTypes";
import { createGraphSlice } from "./store/graphSlice";
import { createSelectionSlice } from "./store/selectionSlice";
import { createGroupsSlice } from "./store/groupsSlice";
import { createPresetsSlice } from "./store/presetsSlice";
import { createParamsSlice } from "./store/paramsSlice";
import { createNodeEditsSlice } from "./store/nodeEditsSlice";
import { createDrumKitSlice } from "./store/drumKitSlice";
import { createRecordingSlice } from "./store/recordingSlice";
import { createPluginsSlice } from "./store/pluginsSlice";
import { createMidiSlice } from "./store/midiSlice";
import { createSettingsSlice } from "./store/settingsSlice";
import { createPanelsSlice } from "./store/panelsSlice";
import { createArrangementSlice } from "./store/arrangementSlice";
import { createTransportSlice } from "./store/transportSlice";
import { createFilesSlice } from "./store/filesSlice";
import { createBridgeEventsSlice } from "./store/bridgeEventsSlice";

export {
  CANVAS_GRID_SIZE,
  DOCK_DEFAULT_HEIGHT,
  DOCK_MIN_HEIGHT,
  PALETTE_DEFAULT_WIDTH,
  PALETTE_MIN_WIDTH,
  PALETTE_MAX_WIDTH,
  ARRANGEMENT_ZOOM_MIN,
  ARRANGEMENT_ZOOM_MAX,
} from "./store/constants";
export type { EditorPanelKind, DockTab } from "./store/constants";
export {
  edgesTargeting,
  midiMappingsForParam,
  modulationSpan,
  isParamAutomated,
  paramOptions,
  paramAffectsLatency,
} from "./store/selectors";
export type { GraphStore, LoomNode, LoomEdge } from "./store/storeTypes";

export const useGraphStore = create<GraphStore>((set, get) => ({
  ...createGraphSlice(set, get),
  ...createSelectionSlice(set, get),
  ...createGroupsSlice(set, get),
  ...createPresetsSlice(set, get),
  ...createParamsSlice(set, get),
  ...createNodeEditsSlice(set, get),
  ...createDrumKitSlice(set, get),
  ...createRecordingSlice(set, get),
  ...createPluginsSlice(set, get),
  ...createMidiSlice(set, get),
  ...createSettingsSlice(set, get),
  ...createPanelsSlice(set, get),
  ...createArrangementSlice(set, get),
  ...createTransportSlice(set, get),
  ...createFilesSlice(set, get),
  ...createBridgeEventsSlice(set, get),
}));

// Close the editor when its node goes away.
// Kind check: new projects reuse ids.
useGraphStore.subscribe((s, prev) => {
  const open = s.openEditor;
  if (!open || s.nodes === prev.nodes) return;
  const idStr = String(open.nodeId);
  const node = s.nodes.find((n) => n.id === idStr);
  if (!node || node.data.kind !== open.kind) useGraphStore.getState().closeNodeEditor();
});

// True when arrays differ only in position.
// `dragging` and `selected` still count.
function sameNodesIgnoringPosition(a: LoomNode[], b: LoomNode[]): boolean {
  if (a === b) return true;
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    const x = a[i];
    const y = b[i];
    if (x === y) continue;
    if (
      x.id !== y.id ||
      x.data !== y.data ||
      x.type !== y.type ||
      x.selected !== y.selected ||
      x.dragging !== y.dragging ||
      x.hidden !== y.hidden ||
      x.measured?.width !== y.measured?.width ||
      x.measured?.height !== y.measured?.height
    ) {
      return false;
    }
  }
  return true;
}

/**
 * s.nodes without drag-tick re-renders.
 * Positions can be stale. Never read them.
 */
export function useNodesIgnoringPosition(): LoomNode[] {
  return useStoreWithEqualityFn(useGraphStore, (s) => s.nodes, sameNodesIgnoringPosition);
}
