// Dock, palette, overview, reveal, rename and window controls.

import * as bridge from "@/bridge";
import type { NodeDescriptor } from "@/types";
import {
  type DockTab,
  type EditorPanelKind,
  DOCK_DEFAULT_HEIGHT,
  DOCK_MIN_HEIGHT,
  PALETTE_DEFAULT_WIDTH,
  PALETTE_MIN_WIDTH,
  PALETTE_MAX_WIDTH,
} from "./constants";
import { applySelection, patchNodeDescriptor } from "./flow";
import { saveArrangementViewSoon } from "./arrangementSlice";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface PanelsSlice {
  // One dock, one visible tab. Null hides it.
  dockTab: DockTab | null;
  // Restored when the editor closes.
  dockTabBeforeEditor: DockTab | null;
  // Persisted in AppSettings. Fullscreen never hides the toolbar.
  dockHeight: number;
  isDockFullscreen: boolean;
  showDockTab: (tab: DockTab) => void;
  // Shows that tab, or hides it if showing.
  toggleDockTab: (tab: DockTab) => void;
  hideDock: () => void;
  setDockHeight: (px: number) => void;
  toggleDockFullscreen: () => void;

  // Open node editor. One slot, view state only.
  openEditor: { nodeId: number; kind: EditorPanelKind } | null;

  // Starts true: MainWindow launches maximised. Push events correct it.
  isWindowMaximized: boolean;

  // --- Node editor ---
  openNodeEditor: (nodeId: number, kind: EditorPanelKind) => void;
  closeNodeEditor: () => void;
  // Palette visibility, not persisted.
  isPaletteOpen: boolean;
  togglePalette: () => void;
  // Palette width in px.
  paletteWidth: number;
  setPaletteWidth: (px: number) => void;

  // Adds or removes Overview references, then one refresh().
  setNodeInOverview: (nodeIds: number[], inOverview: boolean) => Promise<void>;
  // Commits one Overview position, once per gesture.
  setOverviewNodePosition: (nodeId: number, x: number, y: number) => Promise<void>;
  // A whole drag as one undo step.
  setOverviewNodePositions: (moves: bridge.NodeMove[]) => Promise<void>;
  // Enters the node's group, selects it, exits dock fullscreen.
  // Canvas.tsx then centres it: only it has setCenter.
  revealNodeInGraph: (nodeId: number) => void;
  pendingRevealNodeId: number | null;
  // Reads and clears atomically, so centring happens once.
  consumePendingReveal: () => number | null;
  // Ctrl+R: the node's title consumes this.
  pendingRenameNodeId: number | null;
  requestNodeRename: (nodeId: number) => void;
  consumePendingRename: () => void;

  // See isWindowMaximized.
  fetchIsWindowMaximized: () => Promise<void>;
  minimizeWindow: () => Promise<void>;
  toggleMaximizeWindow: () => Promise<void>;
  closeWindow: () => Promise<void>;
  // Call straight from onMouseDown: timing matters natively.
  startWindowDrag: () => void;
}

export const createPanelsSlice = (set: StoreSet, get: StoreGet): PanelsSlice => ({
  dockTab: null,
  dockTabBeforeEditor: null,
  dockHeight: DOCK_DEFAULT_HEIGHT,
  isDockFullscreen: false,
  openEditor: null,
  isPaletteOpen: true,
  paletteWidth: PALETTE_DEFAULT_WIDTH,
  pendingRevealNodeId: null,
  pendingRenameNodeId: null,
  isWindowMaximized: true,   // matches MainWindow's own launch-maximised default
  showDockTab: (tab) => set({ dockTab: tab }),
  toggleDockTab: (tab) => set((s) => ({ dockTab: s.dockTab === tab ? null : tab })),
  hideDock: () => set({ dockTab: null }),
  setDockHeight: (px) => {
    set({ dockHeight: Math.min(4000, Math.max(DOCK_MIN_HEIGHT, Math.round(px))) });
    saveArrangementViewSoon(get);
  },
  toggleDockFullscreen: () => {
    set((s) => ({ isDockFullscreen: !s.isDockFullscreen }));
    saveArrangementViewSoon(get);
  },

  openNodeEditor: (nodeId, kind) =>
    set((s) => ({
      openEditor: { nodeId, kind },
      dockTabBeforeEditor: s.dockTab === "editor" ? s.dockTabBeforeEditor : s.dockTab,
      dockTab: "editor",
    })),
  closeNodeEditor: () =>
    set((s) => ({
      openEditor: null,
      dockTab: s.dockTab === "editor" ? s.dockTabBeforeEditor : s.dockTab,
      dockTabBeforeEditor: null,
    })),

  togglePalette: () => set((s) => ({ isPaletteOpen: !s.isPaletteOpen })),

  setPaletteWidth: (px) =>
    set({ paletteWidth: Math.min(PALETTE_MAX_WIDTH, Math.max(PALETTE_MIN_WIDTH, Math.round(px))) }),

  setNodeInOverview: async (nodeIds, inOverview) => {
    set((s) => ({
      nodes: nodeIds.reduce(
        (nodes, id) =>
          patchNodeDescriptor(nodes, id, (d) => {
            const next: NodeDescriptor = { ...d };
            if (inOverview) {
              next.inOverview = true;
            } else {
              delete next.inOverview;
              delete next.overviewX;
              delete next.overviewY;
            }
            return next;
          }),
        s.nodes
      ),
    }));
    await Promise.all(nodeIds.map((id) => bridge.setNodeInOverview(id, inOverview)));
    await get().syncState();
  },

  setOverviewNodePosition: async (nodeId, x, y) => {
    set((s) => ({
      nodes: patchNodeDescriptor(s.nodes, nodeId, (d) => ({ ...d, overviewX: x, overviewY: y })),
    }));
    await bridge.setOverviewNodePosition(nodeId, x, y);
    await get().syncState();
  },

  setOverviewNodePositions: async (moves) => {
    const byId = new Map(moves.map((m) => [m.nodeId, m]));
    set((s) => ({
      nodes: s.nodes.map((n) => {
        const move = byId.get(n.data.id);
        return move ? { ...n, data: { ...n.data, overviewX: move.x, overviewY: move.y } } : n;
      }),
    }));
    await bridge.setOverviewNodePositions(moves);
    await get().syncState();
  },

  revealNodeInGraph: (nodeId) => {
    const byId = new Map(get().nodes.map((n) => [n.data.id, n]));

    // Ancestor groups, outermost first.
    const chain: number[] = [];
    let current = byId.get(nodeId);
    while (current && current.data.parentGroupId) {
      chain.unshift(current.data.parentGroupId);
      current = byId.get(current.data.parentGroupId);
    }

    const nodeIdStr = String(nodeId);
    set((s) => ({
      groupViewStack: chain,
      pendingRevealNodeId: nodeId,
      isDockFullscreen: false,
      nodes: applySelection(s.nodes, (n) => n.id === nodeIdStr),
    }));
  },

  consumePendingReveal: () => {
    const id = get().pendingRevealNodeId;
    if (id !== null) set({ pendingRevealNodeId: null });
    return id;
  },

  requestNodeRename: (nodeId) => set({ pendingRenameNodeId: nodeId }),
  consumePendingRename: () => {
    if (get().pendingRenameNodeId !== null) set({ pendingRenameNodeId: null });
  },

  fetchIsWindowMaximized: async () => {
    const maximized = await bridge.isWindowMaximized();
    set({ isWindowMaximized: maximized });
  },

  minimizeWindow: async () => {
    await bridge.minimizeWindow();
  },

  toggleMaximizeWindow: async () => {
    const maximized = await bridge.toggleMaximizeWindow();
    set({ isWindowMaximized: maximized });
  },

  closeWindow: async () => {
    await bridge.closeWindow();
  },

  startWindowDrag: () => {
    void bridge.startWindowDrag();
  },
});
