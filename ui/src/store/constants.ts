// Layout constants for the store and its panels.

import type { NodeKind } from "@/types";

// React Flow's default dot spacing, so snaps hit dots.
export const CANVAS_GRID_SIZE = 20;
export const snapCoord = (v: number) => Math.round(v / CANVAS_GRID_SIZE) * CANVAS_GRID_SIZE;

// Node kinds with an "Edit" button. See EditorPanel.tsx.
export type EditorPanelKind = Extract<
  NodeKind,
  "pianoroll" | "audioLoop" | "curveLfo" | "oscillator" | "saturation" | "sequencer"
>;

// One height for all dock tabs. CSS shrinks the dock first.
export type DockTab = "editor" | "arrangement" | "overview" | "midi";
export const DOCK_DEFAULT_HEIGHT = 300;
export const DOCK_MIN_HEIGHT = 120;

// Palette width, session only.
export const PALETTE_DEFAULT_WIDTH = 240;
export const PALETTE_MIN_WIDTH = 180;
export const PALETTE_MAX_WIDTH = 640;
export const ARRANGEMENT_ZOOM_MIN = 1 / 32;   // 1.5px per bar: a whole long song fits on screen
export const ARRANGEMENT_ZOOM_MAX = 64;   // 768px per beat: a 1/16-beat step is 48px wide
