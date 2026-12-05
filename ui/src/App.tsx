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
import { installAutomation } from "@/automation/automation";
import { ProposalPicker } from "@/automation/ProposalPicker";

// Next zoom step; `zoom` may sit between steps.
function stepPageZoom(zoom: number, direction: 1 | -1): number {
  const eps = 1e-3;
  if (direction > 0) return PAGE_ZOOM_STEPS.find((z) => z > zoom + eps) ?? PAGE_ZOOM_STEPS[PAGE_ZOOM_STEPS.length - 1];
  return [...PAGE_ZOOM_STEPS].reverse().find((z) => z < zoom - eps) ?? PAGE_ZOOM_STEPS[0];
}

const isSelfTest = new URLSearchParams(window.location.search).get("selftest") === "1";
const isShot = new URLSearchParams(window.location.search).get("shot") !== null;

// SVG, not Unicode: font glyphs don't line up.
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

// "Restore down" glyph, shown when maximised.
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
 * The only header and the window's title bar.
 * Controls stop mousedown and double-click propagation.
 * Otherwise they start window drags or toggle maximise.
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

  // A bare click must not move or restore the window.
  // So drag only past a movement threshold.
  // Otherwise a double-click restores on its first press.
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

      {/* Transport cluster, centred in the free space. */}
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
      <ControlApiBadge />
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

function ControlApiBadge() {
  const clients = useGraphStore((s) => s.controlApi?.clients ?? 0);
  if (clients === 0) return null;
  return (
    <span className="control-api-badge" title={`${clients} Control API client${clients === 1 ? "" : "s"} connected`}>
      <span className="control-api-badge__dot" />
      API
    </span>
  );
}

// SVG chevron: left while open, right while closed.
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
 * Palette with a hide tab.
 * Stays mounted while hidden, keeping its state.
 */
function PaletteDock() {
  const isOpen = useGraphStore((s) => s.isPaletteOpen);
  const togglePalette = useGraphStore((s) => s.togglePalette);
  const width = useGraphStore((s) => s.paletteWidth);
  const setPaletteWidth = useGraphStore((s) => s.setPaletteWidth);

  // Right-edge drag handle.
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
  const fetchControlApi = useGraphStore((s) => s.fetchControlApi);
  const [isSettingsOpen, setIsSettingsOpen] = useState(false);
  const [isShortcutsOpen, setIsShortcutsOpen] = useState(false);
  const [isAboutOpen, setIsAboutOpen] = useState(false);
  const [isExportSongOpen, setIsExportSongOpen] = useState(false);

  useEffect(() => {
    void refresh().finally(() => void frontendReady());
    subscribeToBridgeEvents();
    // The wire visualizer needs this at launch.
    void fetchMeterIntensity();
    // Confirm the real maximise state at mount.
    void fetchIsWindowMaximized();
    // The debug overlay needs this at launch.
    void fetchGeneralSettings();
    void fetchArrangementView();
    // Grid, minimap and zoom step need this at launch.
    void fetchVisualSettings();
    // The click toggle shows persisted state.
    void fetchMetronome();
    void fetchControlApi();
    installAutomation();
  }, [
    fetchControlApi,
    refresh,
    subscribeToBridgeEvents,
    fetchMeterIntensity,
    fetchIsWindowMaximized,
    fetchGeneralSettings,
    fetchArrangementView,
    fetchVisualSettings,
    fetchMetronome,
  ]);

  // WebView2 reloads on Ctrl+R, but Ctrl+R renames here.
  // So reload is blocked and lives on F5.
  // Capture phase, preventDefault only, so rename still runs.
  // Zoom keys are handled here. WebView2 disables its own.
  // File menu keys work while typing, never stacking dialogs.
  // preventDefault always runs, blocking WebView2 defaults.
  useEffect(() => {
    function onKeyDown(e: KeyboardEvent) {
      const ctrl = (e.ctrlKey || e.metaKey) && !e.altKey;
      const key = e.key.toLowerCase();
      // Popovers have role="dialog" too, but aren't modal.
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
      {/* CSS hides app-root__main while the dock is fullscreen.
          The toolbar stays usable. */}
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
      <ProposalPicker />
    </div>
  );
}
