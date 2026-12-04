/**
 * NodeKind::Note: a canvas annotation. No inputs, no outputs, no DSP, no
 * live processor at all (see GraphModel.cpp's createProcessorForKind
 * comment), a resizable, colored sticky note the user drops next to a
 * chain to explain what it does. Full design/rationale:
 * the removed spec 2026-08-28-note-node-design (git history).
 *
 * No <Handle> elements anywhere: a Note can never be wired, so it never
 * needs one.
 *
 * Three independent commit granularities (the design spec's own "Undo
 * granularity" section, the load-bearing decision of this feature):
 *  - Text: local React state while the textarea is focused, exactly one
 *    setNoteText call on blur/Escape/Ctrl+Enter. Nothing downstream
 *    consumes the text live, so an intermediate keystroke never leaves this
 *    component; a fifty-character note would otherwise cost fifty undo
 *    steps.
 *  - Font size and color: each a discrete pick, committed immediately via
 *    setNoteStyle, one undo step each.
 *  - Size: local while NodeResizer's drag runs, one setNoteSize on
 *    onResizeEnd, the same drag-then-commit-once contract store.ts's
 *    onNodeDragStop already has for moving a node.
 *
 * noteColor is a KEY, not a color value (NOTE_COLOR_TOKENS below owns the
 * key -> --loom-color-* token mapping, tokens.css's own OKLCH triples).
 * The backend stores it opaquely; see the design spec's "Color is a token
 * key" section for why a free-form picker was rejected.
 */
import { memo, useEffect, useRef, useState } from "react";
import { NodeResizer, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { Select } from "@/lib/Select";

const NOTE_FONT_SIZES = [11, 13, 16, 20, 28] as const;

// The eight keys the design spec fixes. Order here is also the swatch
// row's own left-to-right order.
const NOTE_COLOR_KEYS = ["neutral", "amber", "emerald", "red", "violet", "purple", "cyan", "sky"] as const;
type NoteColorKey = (typeof NOTE_COLOR_KEYS)[number];

// Maps each stored key to a real tokens.css custom property, referenced
// (never copied) via var(). A ninth color later is therefore a one-line
// addition here with no new CSS, and this map can never silently drift from
// tokens.css's own values the way a duplicated OKLCH triple could.
// --loom-color-purple-400 doesn't exist (tokens.css only defines purple-300
// and purple-500); 300 sits in the same ~70-83% lightness band every other
// entry's own -400 tier does, so the row reads as one consistent brightness
// rather than singling purple out as noticeably darker.
const NOTE_COLOR_TOKENS: Record<NoteColorKey, string> = {
  neutral: "var(--loom-color-neutral-400)",
  amber: "var(--loom-color-amber-400)",
  emerald: "var(--loom-color-emerald-400)",
  red: "var(--loom-color-red-400)",
  violet: "var(--loom-color-violet-400)",
  purple: "var(--loom-color-purple-300)",
  cyan: "var(--loom-color-cyan-400)",
  sky: "var(--loom-color-sky-400)",
};

// noteColor rides the wire as a plain string the backend never validates
// (see the design spec). A hand-edited project file or an older/newer
// frontend build's own key falls back to neutral rather than rendering
// unstyled.
function resolveNoteColor(key: string | undefined): NoteColorKey {
  return (NOTE_COLOR_KEYS as readonly string[]).includes(key ?? "") ? (key as NoteColorKey) : "neutral";
}

function NoteNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const setNoteText = useGraphStore((s) => s.setNoteText);
  const setNoteStyle = useGraphStore((s) => s.setNoteStyle);
  const setNoteSize = useGraphStore((s) => s.setNoteSize);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);

  // Dragging a TOP or LEFT resize handle changes the node's x/y as well as
  // its width/height (the opposite corner is what stays put). React Flow
  // applies that move to local state itself, but nothing persists it: the
  // backend only ever hears about a position from moveNode, which the
  // ordinary drag gesture owns. Without this, a top-left resize looked
  // right until the next full refresh pulled the old position back and the
  // note jumped. Recorded at resize START so the comparison at the end is
  // against where the gesture actually began, rather than against a
  // position React Flow has already mutated.
  const resizeStartPosition = useRef<{ x: number; y: number } | null>(null);

  const [isEditing, setIsEditing] = useState(false);
  const [localText, setLocalText] = useState(data.noteText ?? "");
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  // Same "stay synced to the live value except while actively editing"
  // shape Palette.tsx's PresetRow uses for its own rename field. Covers
  // both an external change (undo/redo) landing while this note isn't being
  // edited, and priming localText with the current value the moment editing
  // starts (the body only runs when !isEditing, so entering edit mode reads
  // whatever was last synced rather than a stale closure).
  useEffect(() => {
    if (!isEditing) setLocalText(data.noteText ?? "");
  }, [data.noteText, isEditing]);

  useEffect(() => {
    if (isEditing) textareaRef.current?.focus();
  }, [isEditing]);

  function beginEditing() {
    // Guards against a double-click gesture that lands INSIDE the textarea
    // itself (e.g. double-click-to-select-a-word) bubbling up to this same
    // handler on the root element and resetting localText mid-edit.
    if (isEditing) return;
    setIsEditing(true);
  }

  function commitText() {
    setIsEditing(false);
    if (localText !== (data.noteText ?? "")) void setNoteText(nodeId, localText);
  }

  const fontSize = data.noteFontSize ?? 13;
  const colorKey = resolveNoteColor(data.noteColor);

  return (
    <>
      <NodeResizer
        minWidth={120}
        minHeight={80}
        isVisible={selected}
        handleClassName="node-resize-handle note-node__resize-handle"
        lineClassName="node-resize-line note-node__resize-line"
        onResizeStart={(_event, params) => {
          resizeStartPosition.current = { x: params.x, y: params.y };
        }}
        onResizeEnd={(_event, params) => {
          void setNoteSize(nodeId, params.width, params.height);

          // Only when the gesture actually moved the node. A right/bottom
          // handle (the common case) leaves x/y alone, so the usual resize
          // still costs exactly one undo step; a top/left one costs two,
          // which is the honest price of it being two distinct pieces of
          // persisted state with no combined backend call.
          const start = resizeStartPosition.current;
          resizeStartPosition.current = null;
          if (start != null && (start.x !== params.x || start.y !== params.y))
            void onNodeDragStop([{ nodeId: id, position: { x: params.x, y: params.y } }]);
        }}
      />
      <div
        className="note-node"
        style={{ "--note-color": NOTE_COLOR_TOKENS[colorKey] } as React.CSSProperties}
        onDoubleClick={beginEditing}
      >
        <div aria-hidden className="note-node__accent" />
        {isEditing ? (
          <>
            <div className="nodrag note-node__toolbar popup-surface">
              <Select
                className="select--compact note-node__font-select"
                value={fontSize}
                options={NOTE_FONT_SIZES.map((size) => ({ value: size, label: String(size) }))}
                onChange={(v) => void setNoteStyle(nodeId, v, colorKey)}
              />
              <div className="note-node__swatches">
                {NOTE_COLOR_KEYS.map((key) => (
                  <button
                    key={key}
                    type="button"
                    className={`note-node__swatch ${key === colorKey ? "note-node__swatch--active" : ""}`}
                    style={{ "--note-color": NOTE_COLOR_TOKENS[key] } as React.CSSProperties}
                    title={key}
                    onClick={() => void setNoteStyle(nodeId, fontSize, key)}
                  />
                ))}
              </div>
            </div>
            <textarea
              ref={textareaRef}
              className="nodrag nowheel note-node__textarea"
              style={{ fontSize }}
              value={localText}
              onChange={(e) => setLocalText(e.target.value)}
              onBlur={commitText}
              onKeyDown={(e) => {
                // Escape and Ctrl+Enter both commit (there is no separate
                // cancel; an annotation has nothing to protect) by simply
                // blurring, which routes through the same commitText onBlur
                // already calls: one commit path, not two.
                if (e.key === "Escape") e.currentTarget.blur();
                else if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) e.currentTarget.blur();
              }}
            />
          </>
        ) : (
          <div className="note-node__body" style={{ fontSize }}>
            {localText.trim() === "" ? (
              <span className="note-node__placeholder">Double-click to edit</span>
            ) : (
              localText
            )}
          </div>
        )}
      </div>
    </>
  );
}

export const NoteNode = memo(NoteNodeImpl);
