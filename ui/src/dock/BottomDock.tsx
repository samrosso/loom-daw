/**
 * The tabbed area holding all bottom panels.
 * One tab at a time keeps the canvas visible.
 *
 * Header tools are portaled in through dockSlots.tsx.
 * The hint bar shows gestures for whatever is hovered.
 */
import { useCallback, useMemo, useState, type PointerEvent as ReactPointerEvent } from "react";
import { useGraphStore, type DockTab, type EditorPanelKind } from "@/store";
import { LABELS } from "@/Palette";
import { KIND_FAMILY } from "@/lib/kindFamily";
import { PORT_COLORS } from "@/lib/portColors";
import { DockSlotsContext, type DockSlots } from "./dockSlots";
import { EDITOR_HINTS, TAB_HINTS, hintParts } from "./hints";
import { EditorPane } from "@/EditorPanel";
import { ArrangementPane } from "@/ArrangementPanel";
import { OverviewPane } from "@/OverviewPanel";
import { MidiPane } from "@/MidiPanel";
import { tokenColor } from "@/live/overlay/slotStyle";

const MAX_HEIGHT_RATIO = 0.8;

// Type label shown after the node's name.
const EDITOR_TYPE_LABELS: Record<EditorPanelKind, string> = {
  pianoroll: "Piano Roll",
  sequencer: "Sequencer",
  audioLoop: "Audio Loop",
  curveLfo: "Custom Curve",
  oscillator: "Waveform",
  saturation: "Saturation Curve",
};

const FIXED_TABS: { tab: Exclude<DockTab, "editor">; label: string }[] = [
  { tab: "arrangement", label: "Arrangement" },
  { tab: "overview", label: "Overview" },
  { tab: "midi", label: "MIDI" },
];

/** Signal color of a node: MIDI amber, audio cyan, control purple. */
export function editorSignalColor(kind: EditorPanelKind): string {
  const family = KIND_FAMILY[kind];
  return family === "neutral" ? tokenColor("neutral-400") : PORT_COLORS[family];
}

export function BottomDock() {
  const tab = useGraphStore((s) => s.dockTab);
  const openEditor = useGraphStore((s) => s.openEditor);
  const height = useGraphStore((s) => s.dockHeight);
  const isFullscreen = useGraphStore((s) => s.isDockFullscreen);
  const showDockTab = useGraphStore((s) => s.showDockTab);
  const hideDock = useGraphStore((s) => s.hideDock);
  const setDockHeight = useGraphStore((s) => s.setDockHeight);
  const toggleDockFullscreen = useGraphStore((s) => s.toggleDockFullscreen);
  const closeNodeEditor = useGraphStore((s) => s.closeNodeEditor);
  const editorName = useGraphStore((s) => {
    if (!s.openEditor) return "";
    const id = String(s.openEditor.nodeId);
    const node = s.nodes.find((n) => n.id === id);
    return node?.data.name?.trim() || (LABELS as Record<string, string>)[s.openEditor.kind] || s.openEditor.kind;
  });

  const [metaEl, setMetaEl] = useState<HTMLDivElement | null>(null);
  const [toolsEl, setToolsEl] = useState<HTMLDivElement | null>(null);
  const slots = useMemo<DockSlots>(() => ({ meta: metaEl, tools: toolsEl }), [metaEl, toolsEl]);
  const [hoverHint, setHoverHint] = useState<string | null>(null);

  // CSS keeps the canvas above its minimum height.
  const beginResize = useCallback(
    (e: ReactPointerEvent) => {
      e.preventDefault();
      const startY = e.clientY;
      const startHeight = (e.currentTarget.parentElement as HTMLElement).getBoundingClientRect().height;
      document.body.classList.add("bottom-dock-resizing");
      function onMove(ev: PointerEvent) {
        setDockHeight(Math.min(window.innerHeight * MAX_HEIGHT_RATIO, startHeight + (startY - ev.clientY)));
      }
      function onUp() {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        document.body.classList.remove("bottom-dock-resizing");
      }
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
    },
    [setDockHeight]
  );

  // The nearest data-hint or title up from the hovered element.
  const onPointerOver = useCallback((e: ReactPointerEvent<HTMLDivElement>) => {
    let el = e.target as HTMLElement | null;
    let found: string | null = null;
    while (el && el !== e.currentTarget) {
      const hint = el.dataset?.hint ?? el.getAttribute?.("title");
      if (hint) {
        found = hint;
        break;
      }
      el = el.parentElement;
    }
    setHoverHint((prev) => (prev === found ? prev : found));
  }, []);

  if (tab === null || (tab === "editor" && !openEditor)) return null;

  const defaultHint = tab === "editor" && openEditor ? EDITOR_HINTS[openEditor.kind] : TAB_HINTS[tab as Exclude<DockTab, "editor">];
  const hint = hoverHint ?? defaultHint;
  const editorColor = openEditor ? editorSignalColor(openEditor.kind) : "";

  return (
    <div
      className={`bottom-dock ${isFullscreen ? "bottom-dock--fullscreen" : ""}`}
      // Inline height would beat the fullscreen CSS rule.
      style={isFullscreen ? undefined : { flexBasis: height }}
      onPointerOver={onPointerOver}
      onPointerLeave={() => setHoverHint(null)}
    >
      {/* Edited node's halo, targeting Canvas.tsx's .canvas. */}
      {openEditor && tab === "editor" && (
        <style>{`.canvas .react-flow__node[data-id="${openEditor.nodeId}"] { --loom-editing-color: ${editorColor}; outline: 1px solid var(--loom-editing-color); outline-offset: 3px; border-radius: 3px; box-shadow: 0 0 18px -6px var(--loom-editing-color); }`}</style>
      )}
      {!isFullscreen && (
        <div onPointerDown={beginResize} className="bottom-dock__grip" data-hint="[Drag] to resize the panel">
          <i />
        </div>
      )}
      <div className="bottom-dock__header">
        <div className="bottom-dock__tabs" role="tablist">
          {openEditor && (
            <div
              role="tab"
              tabIndex={0}
              aria-selected={tab === "editor"}
              className="tab bottom-dock__tab bottom-dock__tab--editor"
              onClick={() => showDockTab("editor")}
              onKeyDown={(e) => (e.key === "Enter" || e.key === " ") && showDockTab("editor")}
              data-hint={`${EDITOR_TYPE_LABELS[openEditor.kind]} of ${editorName}   [Click] the cross to close it`}
            >
              <span className="bottom-dock__signal" style={{ background: editorColor }} />
              <span className="bottom-dock__tab-name">{editorName}</span>
              {/* Default names already say the type. */}
              {editorName.toLowerCase() !== EDITOR_TYPE_LABELS[openEditor.kind].toLowerCase() && (
                <span className="bottom-dock__tab-type">{EDITOR_TYPE_LABELS[openEditor.kind]}</span>
              )}
              <button
                type="button"
                className="bottom-dock__tab-close"
                aria-label="Close editor"
                onClick={(e) => {
                  e.stopPropagation();
                  closeNodeEditor();
                }}
              >
                <svg viewBox="0 0 10 10" aria-hidden>
                  <path d="M2 2l6 6M8 2l-6 6" />
                </svg>
              </button>
            </div>
          )}
          {FIXED_TABS.map((t) => (
            <button
              key={t.tab}
              type="button"
              role="tab"
              aria-selected={tab === t.tab}
              className="tab bottom-dock__tab"
              onClick={() => showDockTab(t.tab)}
            >
              {t.label}
            </button>
          ))}
        </div>
        <div ref={setMetaEl} className="bottom-dock__meta" />
        <div ref={setToolsEl} className="bottom-dock__tools" />
        <div className="bottom-dock__fixed">
          <button
            type="button"
            className="bottom-dock__icon"
            onClick={toggleDockFullscreen}
            aria-label={isFullscreen ? "Exit fullscreen" : "Fullscreen"}
            data-hint={isFullscreen ? "Exit fullscreen" : "Fullscreen: the panel takes the canvas's place"}
          >
            <svg viewBox="0 0 16 16" aria-hidden>
              {isFullscreen ? (
                <path d="M13.5 6.5h-4v-4M2.5 9.5h4v4M9.5 6.5 14 2M6.5 9.5 2 14" />
              ) : (
                <path d="M9.5 2.5h4v4M6.5 13.5h-4v-4M13.5 2.5 9 7M2.5 13.5 7 9" />
              )}
            </svg>
          </button>
          <button
            type="button"
            className="bottom-dock__icon"
            onClick={hideDock}
            aria-label="Hide panel"
            data-hint="Hide the panel. The toolbar's MIDI, Overview and Arrange bring it back"
          >
            <svg viewBox="0 0 16 16" aria-hidden>
              <path d="m4 6 4 4 4-4" />
            </svg>
          </button>
        </div>
      </div>
      <div className="bottom-dock__body">
        <DockSlotsContext.Provider value={slots}>
          {tab === "editor" && openEditor && <EditorPane key={`${openEditor.kind}:${openEditor.nodeId}`} />}
          {tab === "arrangement" && <ArrangementPane />}
          {tab === "overview" && <OverviewPane />}
          {tab === "midi" && <MidiPane />}
        </DockSlotsContext.Provider>
      </div>
      <div className="bottom-dock__hints" aria-live="off">
        {hintParts(hint).map((p, i) =>
          p.key ? (
            <kbd key={i} className="bottom-dock__key">
              {p.text}
            </kbd>
          ) : (
            <span key={i}>{p.text}</span>
          )
        )}
      </div>
    </div>
  );
}
