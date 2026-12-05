/**
 * Note node: a sticky annotation, no ports or processor.
 *
 * Commit granularity, per undo step:
 * Text commits once on blur, Escape or Ctrl+Enter.
 * Font size and color commit per pick.
 * Size commits once on onResizeEnd.
 *
 * noteColor is a token key, stored opaquely by backend.
 */
import { memo, useEffect, useRef, useState } from "react";
import { NodeResizer, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { Select } from "@/lib/Select";

const NOTE_FONT_SIZES = [11, 13, 16, 20, 28] as const;

// Order is the swatch row order.
const NOTE_COLOR_KEYS = ["neutral", "amber", "emerald", "red", "violet", "purple", "cyan", "sky"] as const;
type NoteColorKey = (typeof NOTE_COLOR_KEYS)[number];

// Keys map to tokens.css vars, never copied values.
// No purple-400 token exists; 300 matches brightness.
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

// Backend never validates noteColor; unknown means neutral.
function resolveNoteColor(key: string | undefined): NoteColorKey {
  return (NOTE_COLOR_KEYS as readonly string[]).includes(key ?? "") ? (key as NoteColorKey) : "neutral";
}

function NoteNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const setNoteText = useGraphStore((s) => s.setNoteText);
  const setNoteStyle = useGraphStore((s) => s.setNoteStyle);
  const setNoteSize = useGraphStore((s) => s.setNoteSize);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);

  // Top/left resizes move x/y, which nothing persists.
  // Without this, refresh would make the note jump.
  // Recorded at start, before React Flow mutates it.
  const resizeStartPosition = useRef<{ x: number; y: number } | null>(null);

  const [isEditing, setIsEditing] = useState(false);
  const [localText, setLocalText] = useState(data.noteText ?? "");
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  // Sync with the live value except while editing.
  useEffect(() => {
    if (!isEditing) setLocalText(data.noteText ?? "");
  }, [data.noteText, isEditing]);

  useEffect(() => {
    if (isEditing) textareaRef.current?.focus();
  }, [isEditing]);

  function beginEditing() {
    // A double-click inside the textarea must not reset.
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

          // Only if moved: top/left costs two undo steps.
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
            {/* Keeps textarea focus; blur would unmount this.
                Also catches the portaled font menu. */}
            <div className="nodrag note-node__toolbar popup-surface" onMouseDown={(e) => e.preventDefault()}>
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
                // Blur is the one commit path.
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
