/**
 * Server-authoritative graph store.
 *
 * C++ (via ProjectController) is the single source of truth. Every mutating
 * action here calls the bridge, then re-fetches getGraphState() and replaces
 * the local nodes/edges wholesale — no client-side merge logic that could
 * drift from the backend.
 *
 * DESIGN NOTE: pull-after-mutate for everything the frontend itself
 * initiates — still true as of M5. The one thing that can now change state
 * on its own is a plugin: its own native GUI (or host automation) can move
 * a mapped parameter, and its editor window can be closed from its own
 * titlebar, neither of which the frontend asked for. Both use the push
 * channel this design note used to defer — bridge.onPluginGuiState/
 * onParamChanged, backed by C++'s emitEventIfBrowserIsVisible (§6.1) — via
 * subscribeToBridgeEvents() (store/bridgeEventsSlice.ts), patching just the affected field(s)
 * rather than a full refresh() (a param can arrive at ~30Hz; refetching the
 * whole graph that often would be needless backend churn for a value that's
 * already known).
 *
 * The one exception to "always re-fetch" is node dragging: position changes
 * during a drag are applied to local state only (via applyNodeChanges), so
 * dragging stays smooth at 60fps. The backend only hears about the move once,
 * on drag-stop — see moveNode's contract in ProjectController.h and §2.3's
 * batching guidance.
 *
 * Layout: this file only composes the store and re-exports its public API,
 * so importers keep using "@/store". Each domain lives in its own zustand
 * slice under store/ (graphSlice.ts, nodeEditsSlice.ts, ...), holding both
 * its part of the GraphStore interface and its actions. Shared pieces:
 * storeTypes.ts (GraphStore, StoreSet/StoreGet), flow.ts (descriptor to
 * React Flow conversion and patch helpers), selectors.ts, constants.ts.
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

// Close the bottom editor when its node goes away: delete, undo of an add,
// project load, group dissolve. Every one of those replaces s.nodes, so one
// subscription covers them all instead of patching each action. The kind
// check catches a new project reusing the id for a different node.
useGraphStore.subscribe((s, prev) => {
  const open = s.openEditor;
  if (!open || s.nodes === prev.nodes) return;
  const idStr = String(open.nodeId);
  const node = s.nodes.find((n) => n.id === idStr);
  if (!node || node.data.kind !== open.kind) useGraphStore.getState().closeNodeEditor();
});

// True when two node arrays differ only in position. A drag tick replaces
// s.nodes (applyNodeChanges) with new node objects whose `data` is still the
// same reference, so a consumer that never reads position can compare the
// fields it does read and skip the re-render. `dragging` and `selected` are
// compared too, so drag start/stop and selection changes still get through.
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
 * s.nodes for a component that never reads `position`: it does not re-render
 * on a drag tick, only on a change to topology, data, size or selection. The
 * returned array can carry stale positions, so never read them from it.
 */
export function useNodesIgnoringPosition(): LoomNode[] {
  return useStoreWithEqualityFn(useGraphStore, (s) => s.nodes, sameNodesIgnoringPosition);
}
