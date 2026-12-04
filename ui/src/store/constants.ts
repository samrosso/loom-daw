// Layout constants shared by the store and the panels it sizes.

import type { NodeKind } from "@/types";

// Magnet/grid-snap: matches Background's own default dot spacing
// (Canvas.tsx passes no gap/size, so it renders at ReactFlow's default 20)
// so a snapped node's top-left corner lands exactly on a grid dot.
export const CANVAS_GRID_SIZE = 20;
export const snapCoord = (v: number) => Math.round(v / CANVAS_GRID_SIZE) * CANVAS_GRID_SIZE;

// The node kinds with a bottom-panel "Edit" button — EditorPanel.tsx
// switches on this to pick which panel-content component to render.
export type EditorPanelKind = Extract<
  NodeKind,
  "pianoroll" | "audioLoop" | "curveLfo" | "oscillator" | "saturation" | "sequencer"
>;

// The bottom dock (dock/BottomDock.tsx): one height for every tab. The
// canvas above keeps CANVAS_MIN_HEIGHT whatever the dock asks for (CSS
// shrinks the dock first), so no tab can crush the graph.
export type DockTab = "editor" | "arrangement" | "overview" | "midi";
export const DOCK_DEFAULT_HEIGHT = 300;
export const DOCK_MIN_HEIGHT = 120;

// Left sidebar (palette) width. Same session-only drag-to-resize contract.
export const PALETTE_DEFAULT_WIDTH = 240;
export const PALETTE_MIN_WIDTH = 180;
export const PALETTE_MAX_WIDTH = 640;
export const ARRANGEMENT_ZOOM_MIN = 1 / 32;   // 1.5px per bar: a whole long song fits on screen
export const ARRANGEMENT_ZOOM_MAX = 64;   // 768px per beat: a 1/16-beat step is 48px wide
