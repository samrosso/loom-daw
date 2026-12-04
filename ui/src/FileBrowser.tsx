/**
 * The sidebar's Files tab: a tree over the folders set in Settings > Files.
 *
 * Nothing is pre-scanned. A folder's contents are fetched when it unfolds
 * (store.listFileFolder) and a .loomproj's when it does
 * (store.listProjectContents, off the message thread since a project can be
 * megabytes of XML). Every visible row is flattened into one list on each
 * render, which is what keeps a Shift-range pick and a deep tree simple.
 *
 * A file drops on the canvas as what it can become:
 *  - audio: a Sampler loaded with it (and onto AudioLoopEditor's tracks)
 *  - MIDI: a Piano Roll holding its notes
 *  - preset: the node or group it captured
 *  - a node or group inside a project: a copy of it. Ctrl/Shift pick
 *    several, and the wires between them come along (store.importProjectNodes).
 *
 * The search bar is recursive, unlike the tree, so it runs in the backend
 * (store.searchFiles) and shows a flat list. Its rows are ordinary rows: a
 * matching folder or project still unfolds in place.
 *
 * Playing an audio row opens a preview strip under the tree: the file's
 * waveform and a playhead. A click along the waveform plays from there, also
 * once the sample has ended. The strip owns the 30Hz position, so a tick never
 * re-renders the tree.
 */
import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type CSSProperties,
  type KeyboardEvent,
  type PointerEvent as ReactPointerEvent,
} from "react";
import { useGraphStore } from "@/store";
import type { FileBrowserEntry, NodeKind, PaletteNodeKind, ProjectContentItem, SampleWaveformWindow } from "@/types";
import { kindFamilyClass } from "@/lib/kindFamily";
import { formatElapsed } from "@/lib/format";
import { waveformEnvelopePath } from "@/lib/waveform";
import { useLiveEffect, useLiveSelector } from "@/live/useLive";
import {
  Chevron,
  DRAG_MIDI_PATH_MIME_TYPE,
  DRAG_MIME_TYPE,
  DRAG_PRESET_PATH_MIME_TYPE,
  DRAG_PROJECT_ITEMS_MIME_TYPE,
  DRAG_SAMPLE_PATH_MIME_TYPE,
  FolderIcon,
  GroupIcon,
  KindIcon,
  LABELS,
  PianoRollIcon,
  SamplerIcon,
  setDraggingKind,
  type DragKind,
  type ProjectDragPayload,
} from "@/Palette";

// Shorter than this a recursive search matches too much to be worth a walk.
const MIN_SEARCH_LENGTH = 2;
const SEARCH_DEBOUNCE_MS = 200;

const PREVIEW_BUCKETS = 256;
// The SVG stretches to the sidebar's width: these only set the path's units.
const PREVIEW_VIEW_WIDTH = 256;
const PREVIEW_VIEW_HEIGHT = 44;

// Three nodes wired together, this app's whole idea of a project.
function ProjectIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M5 5.5 L10.5 3.5 M5 6.5 L10.5 12" stroke="currentColor" strokeWidth="1.1" opacity="0.6" />
      <rect x="1.5" y="4" width="4.5" height="4" rx="1" fill="currentColor" />
      <rect x="10" y="1.5" width="4.5" height="4" rx="1" stroke="currentColor" strokeWidth="1.2" />
      <rect x="10" y="10" width="4.5" height="4" rx="1" stroke="currentColor" strokeWidth="1.2" />
    </svg>
  );
}

// Two mini faders: saved settings, not a sound of its own.
function PresetIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M2 5 H14 M2 11 H14" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" opacity="0.5" />
      <circle cx="10" cy="5" r="2" fill="currentColor" />
      <circle cx="5.5" cy="11" r="2" fill="currentColor" />
    </svg>
  );
}

export function fileColorClass(entry: FileBrowserEntry): string {
  switch (entry.kind) {
    case "audio":
      return "palette--audio";
    case "midi":
      return "palette--midi";
    case "project":
      return "palette--project";
    default:
      return "palette--neutral";
  }
}

export function FileGlyph({ entry }: { entry: FileBrowserEntry }) {
  const glyph = {
    folder: <FolderIcon />,
    audio: <SamplerIcon />,
    midi: <PianoRollIcon />,
    project: <ProjectIcon />,
    preset: <PresetIcon />,
  }[entry.kind];
  return (
    <span aria-hidden className="palette__kind-icon">
      {glyph}
    </span>
  );
}

function fileDragKind(entry: FileBrowserEntry): DragKind | null {
  switch (entry.kind) {
    case "audio":
      return "sampler";
    case "midi":
      return "pianoroll";
    case "preset":
      // A node preset's own kind is inside the file, unknown at drag time.
      // "plugin" is the kind with no ports to preview, so the wire-splice
      // highlight stays off while Canvas.tsx's drop still loads the preset.
      return entry.presetIsGroup ? "group" : "plugin";
    default:
      return null;
  }
}

function itemLabel(item: ProjectContentItem): string {
  if (item.name) return item.name;
  if (item.pluginName) return item.pluginName;
  return LABELS[item.kind as PaletteNodeKind] ?? (item.kind === "group" ? "Group" : item.kind);
}

// A parent folder for a search result, so two hits with one name read apart.
export function parentFolderName(path: string): string {
  const segments = path.split(/[\\/]/).filter(Boolean);
  return segments[segments.length - 2] ?? "";
}

function groupKey(projectPath: string, id: number): string {
  return `${projectPath}#${id}`;
}

// One open folder at a time, like Ableton's browser. The open set is always
// a single chain: unfolding a folder keeps only the folders above it, so a
// sibling branch folds away, and folding one keeps only its ancestors.
// Built from the row key (root>folder>...>path, and Windows paths can't hold
// ">"), so the chain follows the tree even under Favorites, whose children
// live elsewhere on disk. The first segment is the root or "search".
export function openChain(rowKey: string, open: boolean): Set<string> {
  const chain = rowKey.split(">").slice(1);
  if (!open) chain.pop();
  return new Set(chain);
}

export function toggled<T>(set: ReadonlySet<T>, value: T): Set<T> {
  const next = new Set(set);
  if (next.has(value)) next.delete(value);
  else next.add(value);
  return next;
}

// What a project row holds: not fetched yet is simply absent from the map.
type ProjectContents = ProjectContentItem[] | "loading" | "unreadable";

interface Selection {
  projectPath: string;
  ids: ReadonlySet<number>;
  anchor: number;
}

type Row =
  | { type: "root"; key: string; entry: FileBrowserEntry; open: boolean; count: number | null }
  | { type: "file"; key: string; depth: number; entry: FileBrowserEntry; open: boolean; subtitle?: string }
  | { type: "item"; key: string; depth: number; projectPath: string; item: ProjectContentItem; open: boolean; hasMembers: boolean }
  | { type: "note"; key: string; depth: number; text: string };

interface RowSource {
  folders: Readonly<Record<string, FileBrowserEntry[] | undefined>>;
  projects: Readonly<Record<string, ProjectContents | undefined>>;
  expanded: ReadonlySet<string>;
  expandedGroups: ReadonlySet<string>;
}

function appendProjectRows(rows: Row[], source: RowSource, projectPath: string, items: ProjectContentItem[], baseDepth: number, parentKey: string) {
  const byParent = new Map<number, ProjectContentItem[]>();
  for (const item of items) {
    const siblings = byParent.get(item.parentGroupId);
    if (siblings) siblings.push(item);
    else byParent.set(item.parentGroupId, [item]);
  }

  const walk = (parentId: number, depth: number) => {
    const siblings = [...(byParent.get(parentId) ?? [])].sort(
      (a, b) => Number(b.kind === "group") - Number(a.kind === "group") || itemLabel(a).localeCompare(itemLabel(b))
    );
    for (const item of siblings) {
      const hasMembers = byParent.has(item.id);
      const open = hasMembers && source.expandedGroups.has(groupKey(projectPath, item.id));
      rows.push({ type: "item", key: `${parentKey}#${item.id}`, depth, projectPath, item, open, hasMembers });
      if (open) walk(item.id, depth + 1);
    }
  };

  walk(0, baseDepth);
}

function appendEntryRows(rows: Row[], source: RowSource, entries: FileBrowserEntry[], depth: number, parentKey: string, withSubtitle = false) {
  for (const entry of entries) {
    const key = `${parentKey}>${entry.path}`;
    const expandable = entry.isDirectory || entry.kind === "project";
    const open = expandable && source.expanded.has(entry.path);
    rows.push({
      type: "file",
      key,
      depth,
      entry,
      open,
      subtitle: withSubtitle ? parentFolderName(entry.path) : undefined,
    });
    if (!open) continue;

    if (entry.kind === "project") {
      const contents = source.projects[entry.path];
      if (contents === undefined || contents === "loading") rows.push({ type: "note", key: `${key}:note`, depth: depth + 1, text: "Loading…" });
      else if (contents === "unreadable") rows.push({ type: "note", key: `${key}:note`, depth: depth + 1, text: "Can't read this project" });
      else if (contents.length === 0) rows.push({ type: "note", key: `${key}:note`, depth: depth + 1, text: "Empty project" });
      else appendProjectRows(rows, source, entry.path, contents, depth + 1, key);
    } else {
      appendFolderChildren(rows, source, entry.path, depth + 1, key);
    }
  }
}

function appendFolderChildren(rows: Row[], source: RowSource, path: string, depth: number, parentKey: string) {
  const children = source.folders[path];
  if (children === undefined) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: "Loading…" });
  else if (children.length === 0) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: "Empty folder" });
  else appendEntryRows(rows, source, children, depth, parentKey);
}

export function StarButton({ entry, onToggle }: { entry: FileBrowserEntry; onToggle: () => void }) {
  return (
    <button
      type="button"
      title={entry.isFavorite ? "Remove from favorites" : "Add to favorites"}
      className={`palette__favorite palette__tree-action ${
        entry.isFavorite ? "palette__favorite--active palette__tree-action--on" : "palette__favorite--idle"
      }`}
      onClick={(e) => {
        e.stopPropagation();
        onToggle();
      }}
    >
      {entry.isFavorite ? "★" : "☆"}
    </button>
  );
}

// Enter/Space on a row that unfolds, since a row is a div: it holds buttons
// of its own (star, preview) and a button can't nest inside a button.
function unfoldKeyHandler(onToggle: () => void) {
  return (e: KeyboardEvent<HTMLDivElement>) => {
    if (e.target !== e.currentTarget || (e.key !== "Enter" && e.key !== " ")) return;
    e.preventDefault();
    onToggle();
  };
}

export function SamplePreviewStrip({ path, onClose }: { path: string; onClose: () => void }) {
  const getSampleWaveformWindow = useGraphStore((s) => s.getSampleWaveformWindow);
  const previewSample = useGraphStore((s) => s.previewSample);
  const stopPreviewSample = useGraphStore((s) => s.stopPreviewSample);

  const [waveform, setWaveform] = useState<SampleWaveformWindow | "error" | null>(null);
  const playheadRef = useRef<HTMLSpanElement>(null);
  const playing = useLiveSelector("samplePreview", "current", (state) => state?.path === path && state.playing);

  useEffect(() => {
    let cancelled = false;
    setWaveform(null);
    void getSampleWaveformWindow(path, 0, 0, PREVIEW_BUCKETS).then((wf) => {
      if (!cancelled) setWaveform(wf.ok ? wf : "error");
    });
    return () => {
      cancelled = true;
    };
  }, [path, getSampleWaveformWindow]);

  const loaded = waveform !== null && waveform !== "error" ? waveform : null;
  const durationSeconds = loaded?.durationSeconds ?? 0;

  useLiveEffect("samplePreview", "current", (state) => {
    const playhead = playheadRef.current;
    if (playhead && durationSeconds > 0) {
      playhead.style.left = `${Math.min(1, (state?.seconds ?? 0) / durationSeconds) * 100}%`;
    }
  });

  const envelope = useMemo(
    () =>
      loaded
        ? waveformEnvelopePath(loaded.minPeaks, loaded.maxPeaks, { width: PREVIEW_VIEW_WIDTH, height: PREVIEW_VIEW_HEIGHT, margin: 2 })
        : "",
    [loaded]
  );

  function playFromPointer(event: ReactPointerEvent<HTMLDivElement>) {
    const box = event.currentTarget.getBoundingClientRect();
    const fraction = Math.min(1, Math.max(0, (event.clientX - box.left) / box.width));
    void previewSample(path, fraction * durationSeconds);
  }

  return (
    <section className="palette__preview-strip" aria-label="Sample preview">
      <div className="palette__preview-header">
        <button
          type="button"
          title={playing ? "Stop preview" : "Play preview"}
          className="ghost-button palette__preview-button"
          onClick={() => void (playing ? stopPreviewSample() : previewSample(path))}
        >
          {playing ? "■" : "▶"}
        </button>
        <span className="truncate-fill palette__entry-label" title={path}>
          {path.split(/[\\/]/).pop()}
        </span>
        {loaded && <span className="palette__tree-tag">{formatElapsed(durationSeconds)}</span>}
        <button type="button" title="Close preview" aria-label="Close preview" className="palette__preview-close" onClick={onClose}>
          ✕
        </button>
      </div>
      {loaded ? (
        <div className="palette__preview-wave waveform-frame" title="Click to play from here" onPointerDown={playFromPointer}>
          <svg viewBox={`0 0 ${PREVIEW_VIEW_WIDTH} ${PREVIEW_VIEW_HEIGHT}`} preserveAspectRatio="none" aria-hidden>
            <line className="waveform-centerline" x1={0} y1={PREVIEW_VIEW_HEIGHT / 2} x2={PREVIEW_VIEW_WIDTH} y2={PREVIEW_VIEW_HEIGHT / 2} />
            <path className="waveform-path" d={envelope} />
          </svg>
          <span ref={playheadRef} aria-hidden hidden={!playing} className="palette__preview-playhead" />
        </div>
      ) : (
        <div className="palette__preview-wave waveform-placeholder">{waveform === "error" ? "Can't read this file" : "Loading…"}</div>
      )}
    </section>
  );
}

export function FilesTab({ active, query }: { active: boolean; query: string }) {
  const listFileFolder = useGraphStore((s) => s.listFileFolder);
  const listProjectContents = useGraphStore((s) => s.listProjectContents);
  const searchFiles = useGraphStore((s) => s.searchFiles);
  const previewSample = useGraphStore((s) => s.previewSample);
  const stopPreviewSample = useGraphStore((s) => s.stopPreviewSample);
  const setFileFavorite = useGraphStore((s) => s.setFileFavorite);

  const [roots, setRoots] = useState<FileBrowserEntry[] | null>(null);
  const [folders, setFolders] = useState<Record<string, FileBrowserEntry[] | undefined>>({});
  const [projects, setProjects] = useState<Record<string, ProjectContents | undefined>>({});
  const [expanded, setExpanded] = useState<ReadonlySet<string>>(() => new Set());
  const [expandedGroups, setExpandedGroups] = useState<ReadonlySet<string>>(() => new Set());
  // The one root unfolded. Undefined until the roots first load, which opens
  // the first; null once the user folds it.
  const [openRoot, setOpenRoot] = useState<string | null | undefined>(undefined);
  const [selection, setSelection] = useState<Selection | null>(null);
  // The file in the strip. It outlives the sound, so an ended sample can be
  // clicked again. Play state is the player's own: what stopped it may be the
  // sample ending, or a Sampler node's picker taking the one voice.
  const [previewPath, setPreviewPath] = useState<string | null>(null);
  const playingPath = useLiveSelector("samplePreview", "current", (state) => (state?.playing ? state.path : null));
  const [search, setSearch] = useState<{ entries: FileBrowserEntry[]; truncated: boolean; loading: boolean } | null>(null);

  const fetchFolder = useCallback(
    async (path: string) => {
      const entries = await listFileFolder(path);
      setFolders((prev) => ({ ...prev, [path]: entries }));
    },
    [listFileFolder]
  );

  const fetchProject = useCallback(
    async (path: string) => {
      setProjects((prev) => ({ ...prev, [path]: prev[path] ?? "loading" }));
      const items = await listProjectContents(path);
      setProjects((prev) => ({ ...prev, [path]: items ?? "unreadable" }));
    },
    [listProjectContents]
  );

  // Refs so reload(), run on tab activation, reads the current fold state
  // without re-firing every time a folder is toggled.
  const expandedRef = useRef(expanded);
  expandedRef.current = expanded;
  const openRootRef = useRef(openRoot);
  openRootRef.current = openRoot;

  // Everything on screen, re-read: a tab that has been hidden may be showing
  // a take recorded or a file moved in the meantime.
  const reload = useCallback(async () => {
    const nextRoots = await listFileFolder("");
    setRoots(nextRoots);
    let root = openRootRef.current;
    if (root === undefined) {
      root = nextRoots[0]?.path ?? null;
      openRootRef.current = root;
      setOpenRoot(root);
    }
    if (root !== null) void fetchFolder(root);
    for (const path of expandedRef.current) {
      if (path.toLowerCase().endsWith(".loomproj")) void fetchProject(path);
      else void fetchFolder(path);
    }
  }, [listFileFolder, fetchFolder, fetchProject]);

  useEffect(() => {
    if (active) {
      void reload();
      return;
    }
    // A preview must not outlive the tab holding its Stop button.
    void stopPreviewSample();
    setPreviewPath(null);
  }, [active, reload, stopPreviewSample]);

  useEffect(
    () => () => {
      void stopPreviewSample();
    },
    [stopPreviewSample]
  );

  useEffect(() => {
    const q = query.trim();
    if (q.length < MIN_SEARCH_LENGTH) {
      setSearch(null);
      return;
    }

    setSearch((prev) => ({ entries: prev?.entries ?? [], truncated: false, loading: true }));
    let stale = false;
    const timer = window.setTimeout(() => {
      void searchFiles(q).then((result) => {
        if (stale || result.cancelled) return;
        setSearch({ entries: result.entries, truncated: result.truncated, loading: false });
      });
    }, SEARCH_DEBOUNCE_MS);

    return () => {
      stale = true;
      window.clearTimeout(timer);
    };
  }, [query, searchFiles]);

  function toggleEntry(row: Extract<Row, { type: "file" }>) {
    const { entry } = row;
    const opening = !row.open;
    setExpanded(openChain(row.key, opening));
    if (!opening) return;
    if (entry.kind === "project") void fetchProject(entry.path);
    else void fetchFolder(entry.path);
  }

  function toggleRoot(entry: FileBrowserEntry) {
    const opening = openRoot !== entry.path;
    setOpenRoot(opening ? entry.path : null);
    setExpanded(new Set());
    if (opening) void fetchFolder(entry.path);
  }

  function togglePreview(path: string) {
    if (playingPath === path) {
      void stopPreviewSample();
    } else {
      void previewSample(path);
      setPreviewPath(path);
    }
  }

  function closePreview() {
    void stopPreviewSample();
    setPreviewPath(null);
  }

  async function toggleFavorite(entry: FileBrowserEntry) {
    await setFileFavorite(entry.path, !entry.isFavorite);
    setSearch((prev) =>
      prev && {
        ...prev,
        entries: prev.entries.map((e) => (e.path === entry.path ? { ...e, isFavorite: !entry.isFavorite } : e)),
      }
    );
    await reload();
  }

  const rows = useMemo(() => {
    const source: RowSource = { folders, projects, expanded, expandedGroups };
    const next: Row[] = [];

    if (search) {
      appendEntryRows(next, source, search.entries, 0, "search", true);
      return next;
    }

    for (const entry of roots ?? []) {
      const open = entry.path === openRoot;
      const count = folders[entry.path]?.length ?? null;
      next.push({ type: "root", key: entry.path, entry, open, count });
      if (open) appendFolderChildren(next, source, entry.path, 0, entry.path);
    }
    return next;
  }, [roots, folders, projects, expanded, expandedGroups, openRoot, search]);

  function clickItem(event: React.MouseEvent, row: Extract<Row, { type: "item" }>) {
    const { projectPath } = row;
    const id = row.item.id;
    const sameProject = selection?.projectPath === projectPath;

    if (event.shiftKey && selection && sameProject) {
      const visible = rows.flatMap((r) => (r.type === "item" && r.projectPath === projectPath ? [r.item.id] : []));
      const from = visible.indexOf(selection.anchor);
      const to = visible.indexOf(id);
      if (from !== -1 && to !== -1) {
        const [start, end] = from < to ? [from, to] : [to, from];
        setSelection({ ...selection, ids: new Set(visible.slice(start, end + 1)) });
        return;
      }
    }

    if (event.ctrlKey || event.metaKey) {
      setSelection({ projectPath, ids: toggled(sameProject ? selection.ids : new Set<number>(), id), anchor: id });
      return;
    }

    setSelection({ projectPath, ids: new Set([id]), anchor: id });
  }

  function startItemDrag(event: React.DragEvent, row: Extract<Row, { type: "item" }>) {
    const { projectPath } = row;
    const id = row.item.id;
    const carriesSelection = selection?.projectPath === projectPath && selection.ids.has(id);
    const ids = carriesSelection ? [...selection.ids] : [id];
    if (!carriesSelection) setSelection({ projectPath, ids: new Set([id]), anchor: id });

    const payload: ProjectDragPayload = { projectPath, ids };
    event.dataTransfer.setData(DRAG_MIME_TYPE, "group");
    event.dataTransfer.setData(DRAG_PROJECT_ITEMS_MIME_TYPE, JSON.stringify(payload));
    event.dataTransfer.effectAllowed = "move";
    setDraggingKind("group");

    if (ids.length > 1) {
      const ghost = document.createElement("div");
      ghost.className = "palette__drag-ghost";
      ghost.textContent = `${ids.length} nodes`;
      document.body.appendChild(ghost);
      event.dataTransfer.setDragImage(ghost, 0, 0);
      window.setTimeout(() => ghost.remove());
    }
  }

  function startFileDrag(event: React.DragEvent, entry: FileBrowserEntry, kind: DragKind) {
    event.dataTransfer.setData(DRAG_MIME_TYPE, kind);
    const payloadType = {
      audio: DRAG_SAMPLE_PATH_MIME_TYPE,
      midi: DRAG_MIDI_PATH_MIME_TYPE,
      preset: DRAG_PRESET_PATH_MIME_TYPE,
    }[entry.kind as "audio" | "midi" | "preset"];
    event.dataTransfer.setData(payloadType, entry.path);
    event.dataTransfer.effectAllowed = "move";
    setDraggingKind(kind);
  }

  function renderRow(row: Row) {
    if (row.type === "note") {
      return (
        <p key={row.key} className="palette__tree-note" style={{ "--tree-depth": row.depth } as CSSProperties}>
          {row.text}
        </p>
      );
    }

    if (row.type === "root") {
      const { entry } = row;
      return (
        <div
          key={row.key}
          role="button"
          tabIndex={0}
          aria-expanded={row.open}
          className="palette__category-header palette__tree-root"
          title={entry.isFavoritesFolder ? undefined : entry.path}
          onClick={() => toggleRoot(entry)}
          onKeyDown={unfoldKeyHandler(() => toggleRoot(entry))}
        >
          <Chevron open={row.open} />
          <span className="palette__category-name palette__tree-root-name">{entry.name}</span>
          {!entry.isFavoritesFolder && <StarButton entry={entry} onToggle={() => void toggleFavorite(entry)} />}
          {row.count !== null && <span className="palette__category-count">{row.count}</span>}
        </div>
      );
    }

    if (row.type === "item") {
      const { item } = row;
      const selected = selection?.projectPath === row.projectPath && selection.ids.has(item.id);
      const toggleGroup = () => setExpandedGroups((prev) => toggled(prev, groupKey(row.projectPath, item.id)));
      return (
        <div
          key={row.key}
          draggable
          aria-selected={selected}
          className={`palette__tree-row palette__tree-row--drag ${kindFamilyClass(item.kind as NodeKind)} ${
            selected ? "palette__tree-row--selected" : ""
          }`}
          style={{ "--tree-depth": row.depth } as CSSProperties}
          title={`${itemLabel(item)} (Ctrl or Shift click to pick several, drag onto the canvas to copy)`}
          onClick={(e) => clickItem(e, row)}
          onDragStart={(e) => startItemDrag(e, row)}
          onDragEnd={() => setDraggingKind(null)}
        >
          {row.hasMembers ? (
            <button
              type="button"
              className="palette__tree-chevron"
              aria-expanded={row.open}
              title={row.open ? "Fold" : "Unfold"}
              onClick={(e) => {
                e.stopPropagation();
                toggleGroup();
              }}
            >
              <Chevron open={row.open} />
            </button>
          ) : (
            <span aria-hidden className="palette__tree-chevron" />
          )}
          {item.kind === "group" ? (
            <span aria-hidden className="palette__kind-icon">
              <GroupIcon />
            </span>
          ) : (
            <KindIcon kind={item.kind as PaletteNodeKind} />
          )}
          <span className="truncate-fill palette__entry-label">{itemLabel(item)}</span>
          {item.name && item.pluginName && <span className="palette__tree-tag">{item.pluginName}</span>}
        </div>
      );
    }

    const { entry } = row;
    const expandable = entry.isDirectory || entry.kind === "project";
    const dragKind = fileDragKind(entry);
    const toggle = () => toggleEntry(row);
    return (
      <div
        key={row.key}
        role={expandable ? "button" : undefined}
        tabIndex={expandable ? 0 : undefined}
        aria-expanded={expandable ? row.open : undefined}
        draggable={dragKind !== null}
        className={`palette__tree-row ${dragKind ? "palette__tree-row--drag" : ""} ${fileColorClass(entry)}`}
        style={{ "--tree-depth": row.depth } as CSSProperties}
        title={entry.path}
        onClick={expandable ? toggle : undefined}
        onKeyDown={expandable ? unfoldKeyHandler(toggle) : undefined}
        onDragStart={dragKind ? (e) => startFileDrag(e, entry, dragKind) : undefined}
        onDragEnd={dragKind ? () => setDraggingKind(null) : undefined}
      >
        <span aria-hidden className="palette__tree-chevron">
          {expandable && <Chevron open={row.open} />}
        </span>
        <FileGlyph entry={entry} />
        <span className="truncate-fill palette__entry-label">{entry.name}</span>
        {row.subtitle && <span className="palette__tree-tag">{row.subtitle}</span>}
        {entry.kind === "audio" && (
          <button
            type="button"
            title={playingPath === entry.path ? "Stop preview" : "Preview"}
            className={`ghost-button palette__preview-button palette__tree-action ${
              playingPath === entry.path ? "palette__tree-action--on" : ""
            }`}
            onClick={(e) => {
              e.stopPropagation();
              togglePreview(entry.path);
            }}
          >
            {playingPath === entry.path ? "■" : "▶"}
          </button>
        )}
        <StarButton entry={entry} onToggle={() => void toggleFavorite(entry)} />
      </div>
    );
  }

  const noFolders = !search && roots !== null && roots.every((e) => e.isFavoritesFolder || e.isRecordsFolder);

  return (
    <div className={`palette__files-tab ${active ? "" : "palette__files-tab--hidden"}`}>
      {search?.loading && (
        <p className="palette__scanning-note">
          <span aria-hidden className="palette__scanning-dot" />
          Searching…
        </p>
      )}
      <div
        className="palette__tree"
        onClick={(e) => {
          if (e.target === e.currentTarget) setSelection(null);
        }}
      >
        {rows.map(renderRow)}
        {search && !search.loading && search.entries.length === 0 && <p className="palette__empty-message">No matches</p>}
        {search?.truncated && <p className="palette__empty-message">Showing the first 500. Add a word to narrow it down.</p>}
        {noFolders && <p className="palette__empty-message">No folders yet. Add one in Settings, Files.</p>}
      </div>
      {previewPath !== null && <SamplePreviewStrip path={previewPath} onClose={closePreview} />}
    </div>
  );
}
