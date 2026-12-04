/**
 * Toolbar-level transport cluster — Play/Stop, the elapsed-time readout, the
 * BPM field, and the snap-to-grid magnet toggle. The time signature moved
 * to Settings > General. Play/Stop and BPM used to
 * live in Canvas.tsx's own top-right React Flow `Panel`; moved into the
 * app's header (App.tsx) so transport control isn't tied to the canvas
 * being on screen at a particular scroll/zoom/group scope, the same
 * reasoning that already pulled Save/Open/Undo/Redo/Settings/Shortcuts into
 * the header (MenuBar.tsx) and BeatIndicator.tsx before this.
 *
 * SnapToGridButton is its own exported component/box rather than sharing
 * TransportControls' — the two used to be fused into one bordered group
 * purely because they happened to sit in the same canvas corner, despite
 * one being a transport action and the other an unrelated canvas
 * node-placement preference.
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

// The BPM field's right-click menu: shows or hides the tempo lane in the
// Arrangement panel, the same item a knob's menu carries (Knob.tsx). The
// lane is hidden until added here. Removing it deletes its points. An
// arrangement edit, so it undoes like one. The time signature row's toggle
// lives in Settings > General, next to the time signature itself.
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

// Drags like a knob, or click to type (DragNumberInput). Tempo isn't an
// undo step, so each drag step goes straight to the backend: the change is
// heard while dragging.
export function TempoField() {
  const tempo = useGraphStore((s) => s.tempo);
  const setTempo = useGraphStore((s) => s.setTempo);
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  // Settings > Sync: while Link or a MIDI clock leads, the field shows its
  // tempo. A MIDI clock can't be told a tempo, so the field locks then.
  // A change under Link sets the project tempo and proposes it to the session.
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

// SVG, not the ▶/■ text glyphs: those take their size from the font, so the
// two never matched each other or the Record dot. Sized by eye against the
// 10px dot (layout.css): a triangle needs more height and a square less for
// all three to read as equal.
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

// Transport play/stop — a two-button transport (not play/pause): Stop always
// resets the position to the top, same semantics as TransportState::stop().
// The currently-active button is highlighted rather than disabled, since
// both play() and stop() are idempotent no-ops when already in that state.
//
// Automation record: the Record button after Stop, in the same box. Armed
// while stopped, recording while playing; knob moves and Clips picks are
// written into the arrangement (the removed spec 2026-11-07-automation-record-design (git history)). Static like every record control.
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

// Click toggle, a bare button: SnapToGridButton's box holds it, beside the
// magnet, so the transport box keeps only Play/Stop/Record.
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

// Click toggle: a tapered metronome body with its pendulum swung right.
// Engine side is Metronome.h: a click on every beat while playing, mixed
// into the device output only, never into an export.
function MetronomeIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none" className="toolbar-icon-button__svg">
      <path d="M5.5 2.5h5l2.5 11h-10z" stroke="currentColor" strokeWidth="1.3" strokeLinejoin="round" />
      <line x1="8" y1="11" x2="11" y2="4" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <circle cx="10" cy="6.3" r="1.1" fill="currentColor" />
    </svg>
  );
}

// mm:ss.ms — sub-second precision, matching "precise" over a coarser
// mm:ss/hh:mm:ss readout. Clamped at 0 defensively (elapsedSeconds should
// never go negative, but this is a display path, not a safety-critical one,
// so it's a cheap guard rather than an assertion).
function formatElapsed(totalSeconds: number): string {
  const clamped = Math.max(0, totalSeconds);
  const minutes = Math.floor(clamped / 60);
  const seconds = Math.floor(clamped % 60);
  const millis = Math.floor((clamped - Math.floor(clamped)) * 1000);
  return `${String(minutes).padStart(2, "0")}:${String(seconds).padStart(2, "0")}.${String(millis).padStart(3, "0")}`;
}

const ELAPSED_MIN_STEP_SECONDS = 0.1;

// Real elapsed time since the transport last started from zero (launch, or
// the most recent Stop) — the mm:ss.ms counterpart to BeatIndicator.tsx's
// bars/beats readout, sourced from the same ~30Hz transport-position push
// but reading its timeInSeconds field instead of ppqPosition (see
// types.ts's TransportPositionEvent doc comment for why that field, not a
// ppqPosition/tempo division, is what stays exactly correct across a live
// tempo change mid-playback). Isolated in its own memoized component,
// drawn imperatively from the live `elapsedSeconds` key, so the 30Hz tick
// renders nothing — same approach BeatIndicator takes.
function ElapsedTimeFieldImpl() {
  const ref = useRef<HTMLDivElement>(null);
  const shownSeconds = useRef(Number.NEGATIVE_INFINITY);

  useLiveFrame([{ channel: "transport", key: "elapsedSeconds" }], () => {
    const seconds = liveStore.get("transport", "elapsedSeconds") ?? 0;
    // Each text change costs a layout, and milliseconds are unreadable at 30Hz
    // anyway. Forward steps smaller than this are skipped, while a Stop's jump
    // back to zero always goes through at once.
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

// Snap-to-grid toggle, its own bordered box — see this file's own top
// comment for why it's no longer fused into TransportControls above. The
// metronome toggle shares the box, sitting left of the magnet.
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
          // Ctrl/Cmd+click: one-shot "snap every node at this group level
          // to the grid now" instead of toggling the live-snap flag.
          if (e.ctrlKey || e.metaKey) void snapAllToGrid();
          else toggleSnapToGrid();
        }}
        title="Snap to grid (Ctrl+click: align all nodes now)"
        aria-label="Snap to grid"
        className={`ghost-button ghost-button--square${snapToGridEnabled ? " ghost-button--on" : ""}`}
      >
        <MagnetIcon />
      </button>
    </div>
  );
}

// Horseshoe magnet, outlined in currentColor with filled pole tips. Same
// thin-stroke, currentColor idiom as App.tsx's window-control glyphs, so it
// follows the button's own --on/--default color states.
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

// M-MIDI.7: toggles the bottom MIDI mapping panel (MidiPanel.tsx), a text
// label rather than a glyph since no single-character MIDI icon reads as
// unambiguously as the magnet does for snapping. The three panel toggles
// below render a bare button, no box of their own: App.tsx's Toolbar puts
// all three in one shared .toolbar-box--panels segment.
//
// M-MIDI.8: a small activity LED sits to the label's left, lit straight off
// the store's midiControllerActive (bridge.onMidiControllerUpdate, ~30Hz) —
// no client-side timer of its own, since the backend already holds `active`
// true for a short fixed window per message (MainComponent::
// midiActivityHoldTicks) before reporting it false again. Fires on ANY
// incoming controller message, independent of the dock's tab/MIDI Learn
// state, so it's visible feedback that a device is actually sending data
// even with the panel closed.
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

// Toggles the bottom Overview panel (OverviewPanel.tsx) — shaped exactly
// like MidiPanelButton just above: a ghost-button, --on while its tab
// shows (see docs/agents/conventions.md's "shared-class composition"
// rule). No
// activity dot: unlike a MIDI device, there's no background activity for
// this button to report.
export function OverviewPanelButton() {
  const isOverviewOpen = useGraphStore((s) => s.dockTab === "overview");
  const toggleDockTab = useGraphStore((s) => s.toggleDockTab);

  return (
    <button
      type="button"
      onClick={() => toggleDockTab("overview")}
      title="Overview"
      aria-label="Overview"
      className={`ghost-button${isOverviewOpen ? " ghost-button--on" : ""}`}
    >
      Overview
    </button>
  );
}

// Toggles the bottom Arrangement panel (ArrangementPanel.tsx). Same shape
// and classes as OverviewPanelButton just above.
export function ArrangementPanelButton() {
  const isOpen = useGraphStore((s) => s.dockTab === "arrangement");
  const toggleDockTab = useGraphStore((s) => s.toggleDockTab);

  return (
    <button
      type="button"
      onClick={() => toggleDockTab("arrangement")}
      title="Arrangement"
      aria-label="Arrangement"
      className={`ghost-button${isOpen ? " ghost-button--on" : ""}`}
    >
      Arrange
    </button>
  );
}
