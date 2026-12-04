/**
 * The Sampler's and Granular's "Load Sample…" popover: the sidebar's Files
 * tab (FileBrowser.tsx) cut down to audio. Same tree, same rows, same
 * preview strip, so a sample is found the same way in both places.
 *
 *  - The configured folders, Favorites and Records are fold-out roots.
 *    Folders unfold in place and are listed when they open, nothing is
 *    pre-scanned. The fold state outlives the popover, like the sidebar's.
 *  - It opens with the loaded sample's folder unfolded and its row in view.
 *    A sample outside every configured folder gets its folder as an extra
 *    root, so its neighbours stay one click away.
 *  - Two or more letters search every folder (store.searchFiles), audio and
 *    folders only, flat, with the parent folder as a tag.
 *  - Keyboard stays in the search box: arrows move and fold, Enter loads.
 *    With the preview strip open, moving onto a file previews it.
 *  - A click on a file loads it. ▶ previews it without loading.
 *  - "Browse other file…" still reaches the native chooser.
 *  - Arrows either side of the trigger step through the loaded sample's
 *    folder, wrapping at the ends. Disabled with nothing loaded or a
 *    sample alone in its folder.
 */
import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type CSSProperties,
  type KeyboardEvent,
  type MouseEvent as ReactMouseEvent,
} from "react";
import * as Popover from "@radix-ui/react-popover";
import { useGraphStore } from "@/store";
import type { FileBrowserEntry } from "@/types";
import { useLiveSelector } from "@/live/useLive";
import { Chevron, SearchIcon } from "@/Palette";
import { FileGlyph, SamplePreviewStrip, StarButton, fileColorClass, openChain, parentFolderName } from "@/FileBrowser";

const MIN_SEARCH_LENGTH = 2;
const SEARCH_DEBOUNCE_MS = 200;

// Shared by every picker instance, so each opens folded the way the last
// one was left.
// One folder open at a time (FileBrowser.openChain); undefined root means
// none chosen yet, which opens the first.
let rememberedExpanded: ReadonlySet<string> = new Set();
let rememberedOpenRoot: string | null | undefined = undefined;

type Row =
  | { type: "root"; key: string; entry: FileBrowserEntry; open: boolean; count: number | null }
  | { type: "file"; key: string; depth: number; entry: FileBrowserEntry; open: boolean; subtitle?: string }
  | { type: "note"; key: string; depth: number; text: string };

type NavRow = Exclude<Row, { type: "note" }>;

interface RowSource {
  folders: Readonly<Record<string, FileBrowserEntry[] | undefined>>;
  expanded: ReadonlySet<string>;
}

function trimSeparators(path: string): string {
  return path.replace(/[\\/]+$/, "");
}

function baseName(path: string): string {
  const segments = path.split(/[\\/]/).filter(Boolean);
  return segments[segments.length - 1] ?? path;
}

// The folder holding `samplePath`, or "" when it has none.
function parentFolder(samplePath: string): string {
  const cut = samplePath.search(/[\\/][^\\/]*$/);
  if (cut <= 0) return "";
  const folder = samplePath.slice(0, cut);
  // "C:" alone is drive-relative; keep the root separator.
  return folder.endsWith(":") ? samplePath.slice(0, cut + 1) : folder;
}

// The folders to unfold below `rootPath` to reach `folder`, `folder`
// included. Null when `folder` isn't inside `rootPath`. Built on the root's
// own spelling, since that is what the backend's child paths start with.
function folderChain(folder: string, rootPath: string): string[] | null {
  const base = trimSeparators(rootPath);
  const target = trimSeparators(folder);
  if (target.toLowerCase() === base.toLowerCase()) return [];
  const sep = target[base.length];
  if ((sep !== "\\" && sep !== "/") || !target.toLowerCase().startsWith(base.toLowerCase())) return null;

  const chain: string[] = [];
  let current = base;
  for (const segment of target.slice(base.length).split(/[\\/]/).filter(Boolean)) {
    current += sep + segment;
    chain.push(current);
  }
  return chain;
}

function appendEntryRows(rows: Row[], source: RowSource, entries: FileBrowserEntry[], depth: number, parentKey: string, withSubtitle = false) {
  for (const entry of entries) {
    const key = `${parentKey}>${entry.path}`;
    const open = entry.isDirectory && source.expanded.has(entry.path);
    rows.push({ type: "file", key, depth, entry, open, subtitle: withSubtitle ? parentFolderName(entry.path) : undefined });
    if (open) appendFolderChildren(rows, source, entry.path, depth + 1, key);
  }
}

function appendFolderChildren(rows: Row[], source: RowSource, path: string, depth: number, parentKey: string) {
  const children = source.folders[path];
  if (children === undefined) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: "Loading…" });
  else if (children.length === 0) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: "No audio here" });
  else appendEntryRows(rows, source, children, depth, parentKey);
}

function rowDepth(row: NavRow): number {
  return row.type === "root" ? -1 : row.depth;
}

function SamplePickerPanel({
  samplePath,
  onPick,
  onBrowse,
}: {
  samplePath?: string;
  onPick: (path: string) => void;
  onBrowse: () => void;
}) {
  const listFileFolder = useGraphStore((s) => s.listFileFolder);
  const searchFiles = useGraphStore((s) => s.searchFiles);
  const previewSample = useGraphStore((s) => s.previewSample);
  const stopPreviewSample = useGraphStore((s) => s.stopPreviewSample);
  const setFileFavorite = useGraphStore((s) => s.setFileFavorite);

  const [query, setQuery] = useState("");
  const [roots, setRoots] = useState<FileBrowserEntry[] | null>(null);
  // The loaded sample's folder, when no configured root holds it.
  const [extraRoot, setExtraRoot] = useState<FileBrowserEntry | null>(null);
  const [folders, setFolders] = useState<Record<string, FileBrowserEntry[] | undefined>>({});
  const [expanded, setExpanded] = useState<ReadonlySet<string>>(rememberedExpanded);
  const [openRoot, setOpenRoot] = useState<string | null | undefined>(rememberedOpenRoot);
  const [search, setSearch] = useState<{ entries: FileBrowserEntry[]; truncated: boolean; loading: boolean } | null>(null);
  const [cursor, setCursor] = useState<string | null>(null);
  const [previewPath, setPreviewPath] = useState<string | null>(null);
  const playingPath = useLiveSelector("samplePreview", "current", (state) => (state?.playing ? state.path : null));

  const treeRef = useRef<HTMLDivElement>(null);
  // The row to bring into view once it renders: set by the keyboard and on
  // open, never by a fetch landing, so a mouse scroll isn't yanked back.
  const scrollTarget = useRef<{ key: string; block: ScrollLogicalPosition } | null>(null);
  const startedPreview = useRef(false);

  useEffect(() => {
    rememberedExpanded = expanded;
  }, [expanded]);
  useEffect(() => {
    rememberedOpenRoot = openRoot;
  }, [openRoot]);

  const fetchFolder = useCallback(
    async (path: string) => {
      const entries = await listFileFolder(path, true);
      setFolders((prev) => ({ ...prev, [path]: entries }));
    },
    [listFileFolder]
  );

  // Opening: the path down to the loaded sample, or else the folder left
  // unfolded last time.
  useEffect(() => {
    let cancelled = false;
    void (async () => {
      const nextRoots = await listFileFolder("", true);
      if (cancelled) return;

      let nextExpanded = new Set(rememberedExpanded);
      let nextOpenRoot = rememberedOpenRoot === undefined ? nextRoots[0]?.path ?? null : rememberedOpenRoot;
      let extra: FileBrowserEntry | null = null;
      let focusKey: string | null = null;

      const folder = samplePath ? parentFolder(samplePath) : "";
      if (samplePath && folder) {
        // The deepest root wins: Records may sit inside a configured folder.
        let best: { root: FileBrowserEntry; chain: string[] } | null = null;
        for (const root of nextRoots) {
          if (root.isFavoritesFolder) continue;
          const chain = folderChain(folder, root.path);
          if (chain && (!best || root.path.length > best.root.path.length)) best = { root, chain };
        }
        if (best) {
          nextOpenRoot = best.root.path;
          nextExpanded = new Set(best.chain);
          focusKey = [best.root.path, ...best.chain, samplePath].join(">");
        } else {
          extra = { name: baseName(folder), path: folder, isDirectory: true, kind: "folder", isFavorite: false };
          nextOpenRoot = folder;
          nextExpanded = new Set();
          focusKey = `${folder}>${samplePath}`;
        }
      }

      setRoots(nextRoots);
      setExtraRoot(extra);
      setExpanded(nextExpanded);
      setOpenRoot(nextOpenRoot);
      setCursor(focusKey);
      if (focusKey) scrollTarget.current = { key: focusKey, block: "center" };

      if (nextOpenRoot !== null) void fetchFolder(nextOpenRoot);
      for (const path of nextExpanded) void fetchFolder(path);
    })();
    return () => {
      cancelled = true;
    };
  }, [samplePath, listFileFolder, fetchFolder]);

  // A preview started here stops with the popover.
  useEffect(
    () => () => {
      if (startedPreview.current) void stopPreviewSample();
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
        const entries = result.entries.filter((e) => e.isDirectory || e.kind === "audio");
        setSearch({ entries, truncated: result.truncated, loading: false });
        setCursor(null);
      });
    }, SEARCH_DEBOUNCE_MS);

    return () => {
      stale = true;
      window.clearTimeout(timer);
    };
  }, [query, searchFiles]);

  const allRoots = useMemo(() => (extraRoot ? [extraRoot, ...(roots ?? [])] : roots ?? []), [extraRoot, roots]);

  const rows = useMemo(() => {
    const source: RowSource = { folders, expanded };
    const next: Row[] = [];
    if (search) {
      appendEntryRows(next, source, search.entries, 0, "search", true);
      return next;
    }
    for (const entry of allRoots) {
      const open = entry.path === openRoot;
      next.push({ type: "root", key: entry.path, entry, open, count: folders[entry.path]?.length ?? null });
      if (open) appendFolderChildren(next, source, entry.path, 0, entry.path);
    }
    return next;
  }, [allRoots, folders, expanded, openRoot, search]);

  const navRows = useMemo(() => rows.filter((r): r is NavRow => r.type !== "note"), [rows]);

  useEffect(() => {
    const target = scrollTarget.current;
    if (!target) return;
    const el = treeRef.current?.querySelector(`[data-row-key="${CSS.escape(target.key)}"]`);
    if (!el) return;
    el.scrollIntoView({ block: target.block });
    scrollTarget.current = null;
  }, [rows, cursor]);

  function toggleRoot(entry: FileBrowserEntry) {
    const opening = openRoot !== entry.path;
    setOpenRoot(opening ? entry.path : null);
    setExpanded(new Set());
    if (opening) void fetchFolder(entry.path);
  }

  function toggleFolder(row: Extract<Row, { type: "file" }>) {
    const opening = !row.open;
    setExpanded(openChain(row.key, opening));
    if (opening) void fetchFolder(row.entry.path);
  }

  function startPreview(path: string) {
    startedPreview.current = true;
    void previewSample(path);
    setPreviewPath(path);
  }

  function togglePreview(path: string) {
    if (playingPath === path) void stopPreviewSample();
    else startPreview(path);
  }

  function closePreview() {
    void stopPreviewSample();
    setPreviewPath(null);
  }

  async function toggleFavorite(entry: FileBrowserEntry) {
    await setFileFavorite(entry.path, !entry.isFavorite);
    setSearch(
      (prev) =>
        prev && {
          ...prev,
          entries: prev.entries.map((e) => (e.path === entry.path ? { ...e, isFavorite: !entry.isFavorite } : e)),
        }
    );
    // Re-list what's on screen: the star itself, and Favorites appearing
    // or vanishing with the first or last one.
    const nextRoots = await listFileFolder("", true);
    setRoots(nextRoots);
    if (openRoot) void fetchFolder(openRoot);
    for (const path of expanded) void fetchFolder(path);
  }

  function activate(row: NavRow) {
    setCursor(row.key);
    if (row.type === "root") toggleRoot(row.entry);
    else if (row.entry.isDirectory) toggleFolder(row);
    else onPick(row.entry.path);
  }

  function moveCursor(row: NavRow) {
    setCursor(row.key);
    scrollTarget.current = { key: row.key, block: "nearest" };
    if (previewPath !== null && row.type === "file" && row.entry.kind === "audio") startPreview(row.entry.path);
  }

  function onSearchKeyDown(e: KeyboardEvent<HTMLInputElement>) {
    const index = navRows.findIndex((r) => r.key === cursor);
    const current = index === -1 ? null : navRows[index];

    switch (e.key) {
      case "ArrowDown":
      case "ArrowUp": {
        e.preventDefault();
        const step = e.key === "ArrowDown" ? 1 : -1;
        const nextIndex = index === -1 ? (step > 0 ? 0 : navRows.length - 1) : index + step;
        const next = navRows[Math.min(navRows.length - 1, Math.max(0, nextIndex))];
        if (next) moveCursor(next);
        return;
      }
      case "ArrowRight":
      case "ArrowLeft": {
        // In a typed query the arrows move the caret.
        if (query !== "" || !current) return;
        e.preventDefault();
        const expandable = current.type === "root" || current.entry.isDirectory;
        if (e.key === "ArrowRight") {
          if (expandable && !current.open) activate(current);
          else if (expandable && navRows[index + 1]) moveCursor(navRows[index + 1]);
          return;
        }
        if (expandable && current.open) {
          activate(current);
          return;
        }
        // Up to the folder holding this row.
        const depth = rowDepth(current);
        for (let i = index - 1; i >= 0; i--) {
          if (rowDepth(navRows[i]) < depth) {
            moveCursor(navRows[i]);
            return;
          }
        }
        return;
      }
      case "Enter": {
        e.preventDefault();
        // Nothing picked yet: the first file, so "type, Enter" loads the top hit.
        const target = current ?? navRows.find((r) => r.type === "file" && !r.entry.isDirectory);
        if (target) activate(target);
        return;
      }
    }
  }

  // Rows never take focus, so the search box keeps the keyboard after a click.
  const keepFocus = (e: ReactMouseEvent) => e.preventDefault();

  function renderRow(row: Row) {
    if (row.type === "note") {
      return (
        <p key={row.key} className="palette__tree-note" style={{ "--tree-depth": row.depth } as CSSProperties}>
          {row.text}
        </p>
      );
    }

    const isCursor = cursor === row.key;

    if (row.type === "root") {
      const { entry } = row;
      return (
        <div
          key={row.key}
          data-row-key={row.key}
          aria-expanded={row.open}
          className={`palette__category-header palette__tree-root ${isCursor ? "sample-picker__root--cursor" : ""}`}
          title={entry.isFavoritesFolder ? undefined : entry.path}
          onMouseDown={keepFocus}
          onClick={() => activate(row)}
        >
          <Chevron open={row.open} />
          <span className="palette__category-name palette__tree-root-name">{entry.name}</span>
          {!entry.isFavoritesFolder && <StarButton entry={entry} onToggle={() => void toggleFavorite(entry)} />}
          {row.count !== null && <span className="palette__category-count">{row.count}</span>}
        </div>
      );
    }

    const { entry } = row;
    const isAudio = entry.kind === "audio";
    const isLoaded = isAudio && entry.path === samplePath;
    return (
      <div
        key={row.key}
        data-row-key={row.key}
        aria-expanded={entry.isDirectory ? row.open : undefined}
        aria-selected={isCursor}
        className={`palette__tree-row ${fileColorClass(entry)} ${isCursor ? "palette__tree-row--selected" : ""} ${
          isLoaded ? "sample-picker__row--loaded" : ""
        }`}
        style={{ "--tree-depth": row.depth } as CSSProperties}
        title={isAudio ? `${entry.path}\nClick to load` : entry.path}
        onMouseDown={keepFocus}
        onClick={() => activate(row)}
      >
        <span aria-hidden className="palette__tree-chevron">
          {entry.isDirectory && <Chevron open={row.open} />}
        </span>
        <FileGlyph entry={entry} />
        <span className="truncate-fill palette__entry-label">{entry.name}</span>
        {row.subtitle && <span className="palette__tree-tag">{row.subtitle}</span>}
        {isLoaded && <span className="sample-picker__loaded-tag">loaded</span>}
        {isAudio && (
          <button
            type="button"
            title={playingPath === entry.path ? "Stop preview" : "Preview"}
            className={`ghost-button palette__preview-button palette__tree-action ${playingPath === entry.path ? "palette__tree-action--on" : ""}`}
            onClick={(e) => {
              e.stopPropagation();
              setCursor(row.key);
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

  const noFolders = !search && roots !== null && !extraRoot && roots.every((e) => e.isFavoritesFolder || e.isRecordsFolder);

  return (
    <>
      <div className="palette__search">
        <span className="palette__search-icon-wrap">
          <SearchIcon />
        </span>
        <input
          type="text"
          autoFocus
          value={query}
          onChange={(e) => setQuery(e.target.value)}
          onKeyDown={onSearchKeyDown}
          placeholder="Search all folders…"
          title="Arrows move and fold, Enter loads"
          className="palette__search-input"
        />
      </div>
      {search?.loading && (
        <p className="palette__scanning-note">
          <span aria-hidden className="palette__scanning-dot" />
          Searching…
        </p>
      )}
      <div ref={treeRef} className="palette__tree sample-picker__tree">
        {roots === null && <p className="palette__empty-message">Loading…</p>}
        {rows.map(renderRow)}
        {search && !search.loading && search.entries.length === 0 && <p className="palette__empty-message">No matches</p>}
        {search?.truncated && <p className="palette__empty-message">Showing the first 500. Add a word to narrow it down.</p>}
        {noFolders && <p className="palette__empty-message">No folders yet. Add one in Settings, Files.</p>}
      </div>
      {previewPath !== null && <SamplePreviewStrip path={previewPath} onClose={closePreview} />}
      <div className="sample-picker__footer">
        <button type="button" className="sample-picker__browse" onClick={onBrowse}>
          Browse other file…
        </button>
        <span aria-hidden className="sample-picker__hint">
          ↑↓ ←→ Enter
        </span>
      </div>
    </>
  );
}

// The popover body, for any Popover.Root: the Sampler's trigger button
// below, and DrumKitNode.tsx's pads, anchored on the pad.
export function SamplePickerContent({
  samplePath,
  onPick,
  onBrowse,
}: {
  samplePath?: string;
  onPick: (path: string) => void;
  onBrowse: () => void;
}) {
  return (
    <Popover.Portal>
      <Popover.Content side="right" align="start" sideOffset={8} className="nodrag sample-picker popup-surface">
        {/* Mounted only while open, so every open starts fresh and a
            preview stops with the popover. */}
        <SamplePickerPanel samplePath={samplePath} onPick={onPick} onBrowse={onBrowse} />
      </Popover.Content>
    </Popover.Portal>
  );
}

// The audio files beside the loaded sample, in the listing's order. Empty
// when nothing is loaded or the folder can't be listed.
function useSiblingSamples(samplePath?: string): string[] {
  const listFileFolder = useGraphStore((s) => s.listFileFolder);
  const [siblings, setSiblings] = useState<string[]>([]);

  useEffect(() => {
    const folder = samplePath ? parentFolder(samplePath) : "";
    if (!folder) {
      setSiblings([]);
      return;
    }
    let cancelled = false;
    void listFileFolder(folder, true).then((entries) => {
      if (cancelled) return;
      setSiblings(entries.filter((e) => !e.isDirectory && e.kind === "audio").map((e) => e.path));
    });
    return () => {
      cancelled = true;
    };
  }, [samplePath, listFileFolder]);

  return siblings;
}

function StepArrow({ direction }: { direction: "left" | "right" }) {
  return (
    <svg width="8" height="8" viewBox="0 0 8 8" aria-hidden>
      <path
        d={direction === "left" ? "M5.5 1 L2.5 4 L5.5 7" : "M2.5 1 L5.5 4 L2.5 7"}
        fill="none"
        stroke="currentColor"
        strokeWidth="1.2"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

export function SamplePicker({
  nodeId,
  samplePath,
  sampleFileName,
}: {
  nodeId: number;
  samplePath?: string;
  sampleFileName?: string;
}) {
  const loadSampleAtPath = useGraphStore((s) => s.loadSampleAtPath);
  const loadSample = useGraphStore((s) => s.loadSample);
  const isLoading = useGraphStore((s) => s.loadingSample[nodeId] ?? false);
  const [open, setOpen] = useState(false);
  const siblings = useSiblingSamples(samplePath);

  const current = samplePath ? siblings.findIndex((p) => p.toLowerCase() === samplePath.toLowerCase()) : -1;
  const canStep = current !== -1 && siblings.length > 1 && !isLoading;

  // Wraps at both ends of the folder.
  function step(delta: number) {
    if (!canStep) return;
    const next = siblings[(current + delta + siblings.length) % siblings.length];
    void loadSampleAtPath(nodeId, next);
  }

  return (
    <div className="sampler-node__picker-row">
      <button
        type="button"
        disabled={!canStep}
        className="nodrag sampler-node__picker-step"
        title="Previous sample in this folder"
        onClick={() => step(-1)}
      >
        <StepArrow direction="left" />
      </button>
      <Popover.Root open={open} onOpenChange={setOpen}>
        <Popover.Trigger asChild>
          <button
            type="button"
            disabled={isLoading}
            className="nodrag sampler-node__picker-trigger"
            title={sampleFileName || "Choose an audio file (WAV/AIFF/FLAC/Ogg/MP3)"}
          >
            {isLoading ? "Loading…" : sampleFileName || "Load Sample…"}
          </button>
        </Popover.Trigger>
        <SamplePickerContent
          samplePath={samplePath}
          onPick={(path) => {
            setOpen(false);
            void loadSampleAtPath(nodeId, path);
          }}
          onBrowse={() => {
            setOpen(false);
            void loadSample(nodeId);
          }}
        />
      </Popover.Root>
      <button
        type="button"
        disabled={!canStep}
        className="nodrag sampler-node__picker-step"
        title="Next sample in this folder"
        onClick={() => step(1)}
      >
        <StepArrow direction="right" />
      </button>
    </div>
  );
}
