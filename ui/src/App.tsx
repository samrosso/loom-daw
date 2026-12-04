import { useEffect, useState } from "react";
import { ReactFlowProvider } from "@xyflow/react";
import { Palette } from "@/Palette";
import { Canvas } from "@/Canvas";
import { BottomDock } from "@/dock/BottomDock";
import { SelfTestPanel } from "@/SelfTestPanel";
import { SettingsDialog } from "@/Settings";
import { ShortcutsDialog } from "@/Shortcuts";
import { AboutDialog } from "@/About";
import { ExportSongDialog } from "@/ExportSong";
import { ConfirmDialogHost } from "@/ConfirmDialog";
import { FreezeDialogHost } from "@/FreezeDialog";
import { ShotDirector } from "@/ShotDirector";
import { BeatIndicator } from "@/BeatIndicator";
import { MenuBar, confirmNewProject } from "@/MenuBar";
import {
  TempoField,
  TransportControls,
  ElapsedTimeField,
  SnapToGridButton,
  MidiPanelButton,
  OverviewPanelButton,
  ArrangementPanelButton,
} from "@/TransportBar";
import { useGraphStore, PALETTE_DEFAULT_WIDTH } from "@/store";
import { PAGE_ZOOM_STEPS } from "@/types";
import { frontendReady } from "@/bridge";

// The next zoom step up or down from `zoom`, which may sit between steps.
function stepPageZoom(zoom: number, direction: 1 | -1): number {
  const eps = 1e-3;
  if (direction > 0) return PAGE_ZOOM_STEPS.find((z) => z > zoom + eps) ?? PAGE_ZOOM_STEPS[PAGE_ZOOM_STEPS.length - 1];
  return [...PAGE_ZOOM_STEPS].reverse().find((z) => z < zoom - eps) ?? PAGE_ZOOM_STEPS[0];
}

const isSelfTest = new URLSearchParams(window.location.search).get("selftest") === "1";
const isShot = new URLSearchParams(window.location.search).get("shot") !== null;

// Flat glyphs for the window-control buttons below — deliberately plain SVG
// rather than Unicode/emoji (unlike Shortcuts/Settings' ⌨/⚙ or Canvas.tsx's
// ▶/■ transport buttons): those render inconsistently sized/positioned
// across system fonts, and a title bar's minimise/maximise/restore/close
// icons need to line up exactly the way a real OS title bar's do.
function MinimizeIcon() {
  return (
    <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden>
      <line x1="0" y1="5" x2="10" y2="5" stroke="currentColor" strokeWidth="1.2" />
    </svg>
  );
}

function MaximizeIcon() {
  return (
    <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden>
      <rect x="0.5" y="0.5" width="9" height="9" fill="none" stroke="currentColor" strokeWidth="1.2" />
    </svg>
  );
}

// Two overlapping square outlines, same simplified (no occlusion masking)
// shape as the app's earlier native-title-bar attempt used — the standard
// "restore down" convention, shown once the window is already maximised.
function RestoreIcon() {
  return (
    <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden>
      <rect x="2.5" y="0.5" width="7" height="7" fill="none" stroke="currentColor" strokeWidth="1.1" />
      <rect x="0.5" y="2.5" width="7" height="7" fill="none" stroke="currentColor" strokeWidth="1.1" />
    </svg>
  );
}

function CloseIcon() {
  return (
    <svg viewBox="0 0 10 10" width="10" height="10" aria-hidden>
      <line x1="0.5" y1="0.5" x2="9.5" y2="9.5" stroke="currentColor" strokeWidth="1.2" />
      <line x1="9.5" y1="0.5" x2="0.5" y2="9.5" stroke="currentColor" strokeWidth="1.2" />
    </svg>
  );
}

/**
 * The app's only header — also the window's only title bar. MainWindow has
 * no OS title bar at all (Main.cpp: setUsingNativeTitleBar(false) +
 * setTitleBarHeight(0)), so this one does everything a native title bar
 * would: draggable empty space, a minimise/maximise/close button group, and
 * (unlike a native title bar) the app's own File/Edit/Help menus plus the
 * whole transport cluster — one header instead of a native one stacked on
 * top of this one.
 *
 * Undo/Redo and Settings/Shortcuts are no longer flat buttons here: they
 * live under Edit and File/Help respectively in MenuBar.tsx, alongside Save/
 * Open Project…, which used to sit in Canvas.tsx's own top-right Panel.
 * Play/Stop, BPM, and the snap-to-grid magnet moved out of that same Panel
 * into TransportBar.tsx's toolbar-level cluster, so transport control isn't
 * tied to the canvas being on screen at a particular scroll/zoom/group
 * scope — see those two files' own top comments for the full rationale.
 *
 * Every interactive control below stops propagation on mousedown *and*
 * double-click (not just mousedown — a double-click's two clicks each
 * bubble their own dblclick-adjacent events too) so using them doesn't also
 * start a window drag or toggle maximise via the header's own handlers.
 */
function Toolbar({
  onOpenSettings,
  onOpenShortcuts,
  onOpenExportSong,
  onOpenAbout,
}: {
  onOpenSettings: () => void;
  onOpenShortcuts: () => void;
  onOpenExportSong: () => void;
  onOpenAbout: () => void;
}) {
  const lastError = useGraphStore((s) => s.lastError);
  const isMaximized = useGraphStore((s) => s.isWindowMaximized);
  const startWindowDrag = useGraphStore((s) => s.startWindowDrag);
  const minimizeWindow = useGraphStore((s) => s.minimizeWindow);
  const toggleMaximizeWindow = useGraphStore((s) => s.toggleMaximizeWindow);
  const closeWindow = useGraphStore((s) => s.closeWindow);

  const stopBubbling = (e: React.SyntheticEvent) => e.stopPropagation();

  // A bare click on the header must NOT move or restore the window — only a
  // real drag should, the way a native title bar behaves. handleStartWindowDrag
  // on the C++ side restores-a-maximised-window-then-moves the moment it's
  // called (SC_MOVE is a documented no-op while maximised, so it has to do
  // the restore itself), so gate that call behind a small pointer-move
  // threshold. Without this the first mousedown of an intended double-click
  // already fires the restore, and the onDoubleClick maximise toggle then
  // just looks like a single click un-maximised the window.
  const beginWindowDragOnThreshold = (e: React.MouseEvent) => {
    if (e.button !== 0) return;
    const startX = e.clientX;
    const startY = e.clientY;
    const thresholdPx = 4;

    const cleanup = () => {
      window.removeEventListener("mousemove", onMove);
      window.removeEventListener("mouseup", cleanup);
    };
    const onMove = (moveEvent: MouseEvent) => {
      const dx = moveEvent.clientX - startX;
      const dy = moveEvent.clientY - startY;
      if (dx * dx + dy * dy >= thresholdPx * thresholdPx) {
        cleanup();
        startWindowDrag();
      }
    };
    window.addEventListener("mousemove", onMove);
    window.addEventListener("mouseup", cleanup);
  };

  return (
    <header
      className="app-toolbar"
      onMouseDown={beginWindowDragOnThreshold}
      onDoubleClick={() => void toggleMaximizeWindow()}
    >
      <span className="app-toolbar__title">Loom</span>
      <div className="app-toolbar__menu" onMouseDown={stopBubbling} onDoubleClick={stopBubbling}>
        <MenuBar
          onOpenSettings={onOpenSettings}
          onOpenShortcuts={onOpenShortcuts}
          onOpenExportSong={onOpenExportSong}
          onOpenAbout={onOpenAbout}
        />
      </div>

      {/* The transport cluster, centered in the header's own free space:
          mx-auto on the group plus the window-control group's ml-1 below
          keeps it optically centred regardless of how wide the menu bar or
          an error message on either side happens to be. */}
      <div
        className="app-toolbar__transport"
        onMouseDown={stopBubbling}
        onDoubleClick={stopBubbling}
      >
        <TempoField />
        <TransportControls />
        <BeatIndicator />
        <ElapsedTimeField />
        <SnapToGridButton />
        <div className="toolbar-box toolbar-box--panels">
          <MidiPanelButton />
          <OverviewPanelButton />
          <ArrangementPanelButton />
        </div>
      </div>

      {lastError && <span className="app-toolbar__error">{lastError}</span>}
      <div
        className="app-toolbar__window-controls"
        onMouseDown={stopBubbling}
        onDoubleClick={stopBubbling}
      >
        <button
          type="button"
          onClick={() => void minimizeWindow()}
          title="Minimise"
          className="app-toolbar__window-button"
        >
          <MinimizeIcon />
        </button>
        <button
          type="button"
          onClick={() => void toggleMaximizeWindow()}
          title={isMaximized ? "Restore" : "Maximise"}
          className="app-toolbar__window-button"
        >
          {isMaximized ? <RestoreIcon /> : <MaximizeIcon />}
        </button>
        <button
          type="button"
          onClick={() => void closeWindow()}
          title="Close"
          className="app-toolbar__window-button app-toolbar__window-button--close"
        >
          <CloseIcon />
        </button>
      </div>
    </header>
  );
}

// Chevron for the palette's collapse tab. Points left while open (click to
// hide), right while closed (click to show). Plain SVG for the same
// font-independence reason as the window-control glyphs above.
function PaletteChevron({ open }: { open: boolean }) {
  return (
    <svg viewBox="0 0 6 10" width="6" height="10" aria-hidden>
      <polyline
        points={open ? "5,1 1,5 5,9" : "1,1 5,5 1,9"}
        fill="none"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

/**
 * Wraps the node palette with a small edge tab that hides/shows it. The
 * palette stays mounted while hidden (CSS display:none), so its active
 * tab, search text and disclosure state survive a toggle. Tab does the
 * same thing from the keyboard (Canvas.tsx's keybinding listener).
 */
function PaletteDock() {
  const isOpen = useGraphStore((s) => s.isPaletteOpen);
  const togglePalette = useGraphStore((s) => s.togglePalette);
  const width = useGraphStore((s) => s.paletteWidth);
  const setPaletteWidth = useGraphStore((s) => s.setPaletteWidth);

  // Right-edge drag handle. Same pointerdown -> window pointermove/pointerup
  // idiom as OverviewPanel.tsx's beginResize, turned sideways.
  const beginResize = (e: React.PointerEvent) => {
    if (e.button !== 0) return;
    e.preventDefault();
    const startX = e.clientX;
    const startWidth = width;
    document.body.classList.add("palette-dock--resizing");
    const onMove = (ev: PointerEvent) => setPaletteWidth(startWidth + (ev.clientX - startX));
    const onUp = () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      document.body.classList.remove("palette-dock--resizing");
    };
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
  };

  return (
    <div
      className={`palette-dock${isOpen ? "" : " palette-dock--closed"}`}
      style={{ "--palette-width": `${width}px` } as React.CSSProperties}
    >
      <Palette />
      {isOpen && (
        <div
          className="palette-dock__resize-handle"
          onPointerDown={beginResize}
          onDoubleClick={() => setPaletteWidth(PALETTE_DEFAULT_WIDTH)}
          title="Drag to resize (double-click: reset)"
        />
      )}
      <button
        type="button"
        className="palette-dock__toggle"
        onClick={togglePalette}
        title={isOpen ? "Hide palette (Tab)" : "Show palette (Tab)"}
        aria-label={isOpen ? "Hide palette" : "Show palette"}
        aria-expanded={isOpen}
      >
        <PaletteChevron open={isOpen} />
      </button>
    </div>
  );
}

export default function App() {
  const refresh = useGraphStore((s) => s.refresh);
  const subscribeToBridgeEvents = useGraphStore((s) => s.subscribeToBridgeEvents);
  const fetchMeterIntensity = useGraphStore((s) => s.fetchMeterIntensity);
  const fetchIsWindowMaximized = useGraphStore((s) => s.fetchIsWindowMaximized);
  const fetchGeneralSettings = useGraphStore((s) => s.fetchGeneralSettings);
  const fetchArrangementView = useGraphStore((s) => s.fetchArrangementView);
  const fetchVisualSettings = useGraphStore((s) => s.fetchVisualSettings);
  const fetchMetronome = useGraphStore((s) => s.fetchMetronome);
  const [isSettingsOpen, setIsSettingsOpen] = useState(false);
  const [isShortcutsOpen, setIsShortcutsOpen] = useState(false);
  const [isAboutOpen, setIsAboutOpen] = useState(false);
  const [isExportSongOpen, setIsExportSongOpen] = useState(false);

  useEffect(() => {
    void refresh().finally(() => void frontendReady());
    subscribeToBridgeEvents();
    // Needed immediately by the canvas's wire visualizer, not just once
    // Settings is opened (unlike pluginFolders/availablePlugins, which only
    // matter while that dialog is on screen).
    void fetchMeterIntensity();
    // The store's isWindowMaximized default just mirrors what Main.cpp
    // happens to do at launch (setFullScreen(true)) — confirm the real
    // native state once at mount rather than trusting that assumption.
    void fetchIsWindowMaximized();
    // Same reasoning as fetchMeterIntensity above: debugInfoEnabled decides
    // whether the canvas's debug overlay mounts at launch, so this can't
    // wait until the Settings dialog is first opened.
    void fetchGeneralSettings();
    void fetchArrangementView();
    // The grid and minimap show at launch, and the zoom shortcuts step
    // from the stored zoom. MainComponent already applied that zoom natively.
    void fetchVisualSettings();
    // The toolbar's click toggle shows the persisted state at launch.
    void fetchMetronome();
  }, [
    refresh,
    subscribeToBridgeEvents,
    fetchMeterIntensity,
    fetchIsWindowMaximized,
    fetchGeneralSettings,
    fetchArrangementView,
    fetchVisualSettings,
    fetchMetronome,
  ]);

  // WebView2 reloads the page on Ctrl+R by default. Ctrl+R is the app's
  // rename shortcut instead (Canvas.tsx, the Arrangement and Audio Loop
  // editors), so the reload is always blocked here and lives on F5.
  // Capture phase, preventDefault only: the rename handlers still run.
  // Ctrl+plus/minus/0 step Settings > Visual's page zoom. The patched
  // WebView2 turns its own zoom keys off once Loom sets a zoom, so these
  // are the only way in, and the stored value never drifts from the view.
  // The File menu's keys live here too: Ctrl+N/S/Shift+S/O/E, Ctrl+, and F1.
  // They work while typing, like in any desktop app, but never stack a
  // second dialog on an open one. preventDefault always runs, so WebView2's
  // own Ctrl+N new window or Ctrl+O open never fires.
  useEffect(() => {
    function onKeyDown(e: KeyboardEvent) {
      const ctrl = (e.ctrlKey || e.metaKey) && !e.altKey;
      const key = e.key.toLowerCase();
      // Every modal dialog renders this overlay. Popovers also carry
      // role="dialog" but are not modal, so they must not block anything.
      const dialogOpen = () => document.querySelector(".panel-dialog__overlay") !== null;
      if (ctrl && ["n", "s", "o", "e", ","].includes(key)) {
        e.preventDefault();
        e.stopPropagation();
        if (e.repeat || dialogOpen()) return;
        const store = useGraphStore.getState();
        if (key === "s") void store.saveProject(e.shiftKey);
        else if (e.shiftKey) return;
        else if (key === "n") confirmNewProject();
        else if (key === "o") void store.loadProject();
        else if (key === "e") setIsExportSongOpen(true);
        else setIsSettingsOpen(true);
      } else if (e.key === "F1" && !e.ctrlKey && !e.altKey && !e.metaKey && !e.shiftKey) {
        e.preventDefault();
        if (!dialogOpen()) setIsShortcutsOpen(true);
      } else if (ctrl && key === "r") {
        e.preventDefault();
      } else if (ctrl && (e.key === "=" || e.key === "+" || e.key === "-" || e.key === "0")) {
        e.preventDefault();
        const { pageZoom, setVisualSettings } = useGraphStore.getState();
        void setVisualSettings({ pageZoom: e.key === "0" ? 1 : stepPageZoom(pageZoom, e.key === "-" ? -1 : 1) });
      } else if (e.key === "F5" && !e.ctrlKey && !e.altKey && !e.metaKey && !e.shiftKey) {
        e.preventDefault();
        window.location.reload();
      }
    }
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, []);

  return (
    <div className="app-root">
      <Toolbar
        onOpenSettings={() => setIsSettingsOpen(true)}
        onOpenShortcuts={() => setIsShortcutsOpen(true)}
        onOpenExportSong={() => setIsExportSongOpen(true)}
        onOpenAbout={() => setIsAboutOpen(true)}
      />
      {/* Hiding app-root__main while the dock is fullscreen is done in CSS
          (panels.css's ".app-root__body:has(.bottom-dock--fullscreen)"
          rule). The toolbar above stays usable regardless, since transport
          control is never optional mid-set. */}
      <div className="app-root__body">
        <div className="app-root__main">
          <PaletteDock />
          <ReactFlowProvider>
            <Canvas />
          </ReactFlowProvider>
          {isSelfTest && <SelfTestPanel />}
          {isShot && <ShotDirector />}
        </div>
        <BottomDock />
      </div>
      <SettingsDialog open={isSettingsOpen} onOpenChange={setIsSettingsOpen} />
      <ShortcutsDialog open={isShortcutsOpen} onOpenChange={setIsShortcutsOpen} />
      <AboutDialog open={isAboutOpen} onOpenChange={setIsAboutOpen} />
      <ExportSongDialog open={isExportSongOpen} onOpenChange={setIsExportSongOpen} />
      <ConfirmDialogHost />
      <FreezeDialogHost />
    </div>
  );
}
