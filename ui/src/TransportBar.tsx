/**
 * Toolbar transport: Play/Stop, time, BPM and snap.
 * In the header, so it doesn't depend on the canvas.
 */
import { memo, useRef, type ReactElement } from "react";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { useGraphStore } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame } from "@/live/useLive";
import { TOOLBAR_BOX_CLASS } from "@/lib/toolbarBox";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";
import { setTempoLaneShown } from "@/arrangement/arrangementMath";
import { useSyncStore } from "@/sync/syncStore";

// BPM right-click menu toggling the tempo lane.
// Removing the lane deletes its points. Undoable.
function ArrangementRowMenu({ shown, onToggle, children }: { shown: boolean; onToggle: () => void; children: ReactElement }) {
  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>{children}</RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="knob__menu popup-surface popup-menu">
          <RadixContextMenu.Item onSelect={onToggle} className="knob__menu-item popup-surface__item">
            {shown ? "Remove from Arrangement" : "Add to Arrangement"}
          </RadixContextMenu.Item>
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}

// Tempo isn't undoable: every drag step goes to the backend.
export function TempoField() {
  const tempo = useGraphStore((s) => s.tempo);
  const setTempo = useGraphStore((s) => s.setTempo);
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  // While Link or MIDI clock leads, shows their tempo.
  // MIDI clock locks the field. Link accepts proposals.
  const syncSource = useSyncStore((s) => s.state?.source ?? "internal");
  const syncTempo = useSyncStore((s) => s.state?.tempo ?? 0);
  const shown = syncSource !== "internal" && syncTempo > 0 ? syncTempo : tempo;

  return (
    <ArrangementRowMenu
      shown={arrangement.tempoLaneShown}
      onToggle={() => void commitArrangement(setTempoLaneShown(arrangement, !arrangement.tempoLaneShown))}
    >
    <label
      className={`${TOOLBAR_BOX_CLASS} tempo-field`}
      title={
        syncSource === "midiClock"
          ? "Tempo from the external MIDI clock (Settings > Sync)"
          : syncSource === "link"
            ? "Ableton Link session tempo. Drag or type to propose a new one (Settings > Sync)"
            : "Tempo at beat 0. Drag to change, click to type. Right-click to add the tempo lane to the Arrangement panel"
      }
    >
      <span className="tempo-field__label">BPM</span>
      <DragNumberInput
        id="tempo-field"
        min={20}
        max={300}
        step={1}
        fineStep={0.1}
        decimals={2}
        className="tempo-field__input"
        readOnly={syncSource === "midiClock"}
        value={shown}
        onChange={(v) => void setTempo(v)}
      />
    </label>
    </ArrangementRowMenu>
  );
}

// SVG, as text glyphs never matched in size.
function PlayIcon() {
  return (
    <svg viewBox="0 0 12 12" width="12" height="12" aria-hidden className="toolbar-icon-button__svg">
      <path d="M1.5 0.5 L11 6 L1.5 11.5 Z" fill="currentColor" />
    </svg>
  );
}

function StopIcon() {
  return (
    <svg viewBox="0 0 12 12" width="12" height="12" aria-hidden className="toolbar-icon-button__svg">
      <rect x="1.5" y="1.5" width="9" height="9" fill="currentColor" />
    </svg>
  );
}

// Stop always rewinds. Active buttons highlight, not disable.
// Record writes knob moves and Clips picks into the arrangement.
export function TransportControls() {
  const isPlaying = useGraphStore((s) => s.isPlaying);
  const play = useGraphStore((s) => s.play);
  const stop = useGraphStore((s) => s.stop);
  const recordArmed = useGraphStore((s) => s.recordArmed);
  const toggleRecord = useGraphStore((s) => s.toggleRecord);

  return (
    <div className={`${TOOLBAR_BOX_CLASS} transport-controls`}>
      <button
        type="button"
        onClick={() => void play()}
        title="Play"
        aria-label="Play"
        className={`ghost-button ghost-button--square${isPlaying ? " ghost-button--on" : ""}`}
      >
        <PlayIcon />
      </button>
      <button
        type="button"
        onClick={() => void stop()}
        title="Stop"
        aria-label="Stop"
        className={`ghost-button ghost-button--square${!isPlaying ? " ghost-button--held" : ""}`}
      >
        <StopIcon />
      </button>
      <RecordArmButton
        state={recordArmState(recordArmed, recordArmed && isPlaying)}
        title={recordArmed ? "Record automation: on (R)" : "Record automation (R)"}
        ariaLabel="Record automation"
        onClick={() => void toggleRecord()}
      />
    </div>
  );
}

// Lives in SnapToGridButton's box.
function MetronomeButton() {
  const metronomeEnabled = useGraphStore((s) => s.metronomeEnabled);
  const toggleMetronome = useGraphStore((s) => s.toggleMetronome);

  return (
    <button
      type="button"
      onClick={() => void toggleMetronome()}
      title={metronomeEnabled ? "Metronome: on" : "Metronome"}
      aria-label="Metronome"
      aria-pressed={metronomeEnabled}
      className={`ghost-button ghost-button--square${metronomeEnabled ? " ghost-button--on" : ""}`}
    >
      <MetronomeIcon />
    </button>
  );
}

// Metronome glyph. Clicks never reach an export.
function MetronomeIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none" className="toolbar-icon-button__svg">
      <path d="M5.5 2.5h5l2.5 11h-10z" stroke="currentColor" strokeWidth="1.3" strokeLinejoin="round" />
      <line x1="8" y1="11" x2="11" y2="4" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <circle cx="10" cy="6.3" r="1.1" fill="currentColor" />
    </svg>
  );
}

// mm:ss.ms, clamped at 0.
function formatElapsed(totalSeconds: number): string {
  const clamped = Math.max(0, totalSeconds);
  const minutes = Math.floor(clamped / 60);
  const seconds = Math.floor(clamped % 60);
  const millis = Math.floor((clamped - Math.floor(clamped)) * 1000);
  return `${String(minutes).padStart(2, "0")}:${String(seconds).padStart(2, "0")}.${String(millis).padStart(3, "0")}`;
}

const ELAPSED_MIN_STEP_SECONDS = 0.1;

// Elapsed time since start, from timeInSeconds.
// That field stays exact across tempo changes.
// Drawn imperatively, so 30Hz ticks render nothing.
function ElapsedTimeFieldImpl() {
  const ref = useRef<HTMLDivElement>(null);
  const shownSeconds = useRef(Number.NEGATIVE_INFINITY);

  useLiveFrame([{ channel: "transport", key: "elapsedSeconds" }], () => {
    const seconds = liveStore.get("transport", "elapsedSeconds") ?? 0;
    // Skip tiny forward steps, saving layout.
    // A reset to zero always shows.
    const step = seconds - shownSeconds.current;
    if (step >= 0 && step < ELAPSED_MIN_STEP_SECONDS) return;
    shownSeconds.current = seconds;
    const text = formatElapsed(seconds);
    if (ref.current && ref.current.textContent !== text) ref.current.textContent = text;
  });

  return (
    <div
      ref={ref}
      className={`${TOOLBAR_BOX_CLASS} elapsed-time-field`}
      title="Elapsed time since play started"
    />
  );
}

export const ElapsedTimeField = memo(ElapsedTimeFieldImpl);

// Snap toggle, with the metronome in the same box.
export function SnapToGridButton() {
  const snapToGridEnabled = useGraphStore((s) => s.snapToGridEnabled);
  const toggleSnapToGrid = useGraphStore((s) => s.toggleSnapToGrid);
  const snapAllToGrid = useGraphStore((s) => s.snapAllToGrid);

  return (
    <div className={TOOLBAR_BOX_CLASS}>
      <MetronomeButton />
      <button
        type="button"
        onClick={(e) => {
          // Ctrl+click snaps all nodes once.
          if (e.ctrlKey || e.metaKey) void snapAllToGrid();
          else toggleSnapToGrid();
        }}
        title="Snap to grid (Ctrl+click: align all nodes now)"
        aria-label="Snap to grid"
        aria-pressed={snapToGridEnabled}
        className={`ghost-button ghost-button--square${snapToGridEnabled ? " ghost-button--on" : ""}`}
      >
        <MagnetIcon />
      </button>
    </div>
  );
}

// Horseshoe magnet in currentColor.
function MagnetIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none" className="toolbar-icon-button__svg">
      <path
        d="M2.5 13.5 V7.5 A5.5 5.5 0 0 1 13.5 7.5 V13.5 H10 V7.5 A2 2 0 0 0 6 7.5 V13.5 Z"
        stroke="currentColor"
        strokeWidth="1.2"
        strokeLinejoin="round"
      />
      <rect x="2.5" y="11" width="3.5" height="2.5" fill="currentColor" />
      <rect x="10" y="11" width="3.5" height="2.5" fill="currentColor" />
    </svg>
  );
}

// MIDI panel toggle, a bare button inside App's box.
// The LED shows any incoming controller message.
// The backend holds `active`, so no client timer.
export function MidiPanelButton() {
  const isMidiPanelOpen = useGraphStore((s) => s.dockTab === "midi");
  const toggleDockTab = useGraphStore((s) => s.toggleDockTab);
  const midiControllerActive = useGraphStore((s) => s.midiControllerActive);

  return (
    <button
      type="button"
      onClick={() => toggleDockTab("midi")}
      title="MIDI mappings"
      aria-label="MIDI mappings"
      aria-pressed={isMidiPanelOpen}
      className={`ghost-button${isMidiPanelOpen ? " ghost-button--on" : ""}`}
    >
      <span
        aria-hidden
        className={`midi-panel-button__dot ${midiControllerActive ? "midi-panel-button__dot--active" : ""}`}
      />
      MIDI
    </button>
  );
}

// Overview panel toggle.
export function OverviewPanelButton() {
  const isOverviewOpen = useGraphStore((s) => s.dockTab === "overview");
  const toggleDockTab = useGraphStore((s) => s.toggleDockTab);

  return (
    <button
      type="button"
      onClick={() => toggleDockTab("overview")}
      title="Overview"
      aria-label="Overview"
      aria-pressed={isOverviewOpen}
      className={`ghost-button${isOverviewOpen ? " ghost-button--on" : ""}`}
    >
      Overview
    </button>
  );
}

// Arrangement panel toggle.
export function ArrangementPanelButton() {
  const isOpen = useGraphStore((s) => s.dockTab === "arrangement");
  const toggleDockTab = useGraphStore((s) => s.toggleDockTab);

  return (
    <button
      type="button"
      onClick={() => toggleDockTab("arrangement")}
      title="Arrangement"
      aria-label="Arrangement"
      aria-pressed={isOpen}
      className={`ghost-button${isOpen ? " ghost-button--on" : ""}`}
    >
      Arrange
    </button>
  );
}
