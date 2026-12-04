// Panel and window chrome: bottom editor, palette, overview, reveal and
// rename requests, and the frameless window controls.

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
  // The bottom dock (dock/BottomDock.tsx): one area under the canvas, one
  // height, one tab visible. dockTab null hides the dock. The tabs are the
  // open node editor (if any), then Arrangement, Overview and MIDI.
  dockTab: DockTab | null;
  // What showed before the editor tab took over, so closing the editor goes
  // back to it (or hides the dock if nothing was showing).
  dockTabBeforeEditor: DockTab | null;
  // Saved with the arrangement view in AppSettings, so both survive a
  // relaunch. Fullscreen hides the canvas and palette, never the toolbar.
  dockHeight: number;
  isDockFullscreen: boolean;
  showDockTab: (tab: DockTab) => void;
  // The toolbar's MIDI / Overview / Arrange buttons: shows that tab, or
  // hides the dock when it is the one already showing.
  toggleDockTab: (tab: DockTab) => void;
  hideDock: () => void;
  setDockHeight: (px: number) => void;
  toggleDockFullscreen: () => void;

  // A node's advanced editor ("Edit" button), shown in the dock's first tab.
  // Frontend-only view state, same category as groupViewStack: which node's
  // editor is open, not graph state. Single slot: opening a second node's
  // editor replaces the first.
  openEditor: { nodeId: number; kind: EditorPanelKind } | null;

  // Custom window chrome (App.tsx's Toolbar, now the app's only title bar):
  // drives the minimise/restore icon. Starts true — MainWindow launches
  // maximised — then kept correct either by toggleMaximizeWindow's own
  // return value or the window-maximize-changed push event (e.g. an Aero
  // Snap triggered by dragging the header, not this store's own toggle
  // call) — see subscribeToBridgeEvents below.
  isWindowMaximized: boolean;

  // --- Node editor (see openEditor's own comment above) ---
  openNodeEditor: (nodeId: number, kind: EditorPanelKind) => void;
  closeNodeEditor: () => void;
  // Left node-palette sidebar visibility. Toggled by the edge arrow in
  // App.tsx and by Tab (Canvas.tsx's keybinding listener). Local UI state,
  // not persisted: a relaunch always starts with the palette open.
  isPaletteOpen: boolean;
  togglePalette: () => void;
  // Palette width in px, dragged by its right edge (App.tsx's PaletteDock).
  paletteWidth: number;
  setPaletteWidth: (px: number) => void;

  // Overview panel — a second, bottom-docked React Flow canvas holding
  // visual references to nodes the user has explicitly opted into (main
  // canvas's right-click "Add to Overview"), for fast control access
  // mid-performance without hunting through group scopes — see
  // the removed spec 2026-08-28-overview-panel-design (git history).
  // It is one of the dock's tabs; a relaunch starts with the dock hidden.
  // Adds/removes nodeIds' Overview reference: one bridge call per id, then
  // a single refresh() — an array so the main canvas's context menu can act
  // on the whole effective selection, the same shape Duplicate/Delete
  // already take there (ContextMenu.tsx).
  setNodeInOverview: (nodeIds: number[], inOverview: boolean) => Promise<void>;
  // Commits one Overview reference's own overviewX/overviewY — called on
  // drag-stop inside OverviewCanvas.tsx (one call per gesture, same
  // contract moveNode has for the main canvas) and by that same file's
  // "place a freshly-added reference at the viewport centre" effect.
  setOverviewNodePosition: (nodeId: number, x: number, y: number) => Promise<void>;
  // A whole Overview drag, every dragged node at once, as one undo step.
  setOverviewNodePositions: (moves: bridge.NodeMove[]) => Promise<void>;
  // Reveal-in-graph: walks parentGroupId up from nodeId to build its
  // ancestor chain (outermost first, same order groupViewStack itself
  // uses), sets groupViewStack to it, marks nodeId selected, and exits
  // dock fullscreen — otherwise the centred view lands on a canvas the
  // user can't see, see the design doc's own note — then sets
  // pendingRevealNodeId for Canvas.tsx's own effect to actually recentre
  // the viewport and consume — setCenter is a React Flow method only the
  // main canvas's own ReactFlowProvider instance can reach.
  revealNodeInGraph: (nodeId: number) => void;
  pendingRevealNodeId: number | null;
  // Reads and clears pendingRevealNodeId in one step, so Canvas.tsx's
  // effect (which must centre the viewport exactly once, not re-trigger on
  // the next unrelated render) gets an atomic "was there one, and it's gone
  // now" check instead of a separate read plus a separate clear.
  consumePendingReveal: () => number | null;
  // Ctrl+R on the main canvas: asks node nodeId's own title field to enter
  // edit mode. The node renderer that owns the title consumes it.
  pendingRenameNodeId: number | null;
  requestNodeRename: (nodeId: number) => void;
  consumePendingRename: () => void;

  // Custom window chrome — see isWindowMaximized's own comment above.
  fetchIsWindowMaximized: () => Promise<void>;
  minimizeWindow: () => Promise<void>;
  toggleMaximizeWindow: () => Promise<void>;
  closeWindow: () => Promise<void>;
  // Fire-and-forget, not awaited by the caller — called directly from the
  // header's onMouseDown so the still-held left button reaches
  // handleStartWindowDrag's win32 trick as close to real time as the bridge
  // round trip allows (see that handler's own comment on why the timing
  // matters).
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

    // Walk parentGroupId up from the node to build its ancestor chain,
    // outermost group first — the same order groupViewStack itself uses
    // (top = current/innermost scope). Stops at the root (parentGroupId 0).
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
