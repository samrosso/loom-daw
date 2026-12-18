import type { FileBrowserEntry } from "@/types";

// Shorter searches match too much.
export const MIN_SEARCH_LENGTH = 2;
export const SEARCH_DEBOUNCE_MS = 200;

export type FileRow = { type: "file"; key: string; depth: number; entry: FileBrowserEntry; open: boolean; subtitle?: string };
export type NoteRow = { type: "note"; key: string; depth: number; text: string };

// "clashing": only entries whose name repeats get one.
export type Subtitles = "none" | "all" | "clashing";

export interface FileRowSource<R> {
  folders: Readonly<Record<string, FileBrowserEntry[] | undefined>>;
  expanded: ReadonlySet<string>;
  emptyText: string;
  // Absent: project entries never expand.
  appendProject?: (rows: (R | FileRow | NoteRow)[], entry: FileBrowserEntry, depth: number, key: string) => void;
}

// Parent folder per search result, so same names differ.
export function parentFolderName(path: string): string {
  const segments = path.split(/[\\/]/).filter(Boolean);
  return segments[segments.length - 2] ?? "";
}

// Row keys chain paths with ">": Windows paths cannot hold it.
export function appendEntryRows<R>(
  rows: (R | FileRow | NoteRow)[],
  source: FileRowSource<R>,
  entries: FileBrowserEntry[],
  depth: number,
  parentKey: string,
  subtitles: Subtitles = "none"
) {
  const nameCounts = new Map<string, number>();
  for (const e of entries) nameCounts.set(e.name, (nameCounts.get(e.name) ?? 0) + 1);
  for (const entry of entries) {
    const withSubtitle = subtitles === "all" || (subtitles === "clashing" && nameCounts.get(entry.name)! > 1);
    const key = `${parentKey}>${entry.path}`;
    const project = entry.kind === "project" && source.appendProject !== undefined;
    const open = (entry.isDirectory || project) && source.expanded.has(entry.path);
    rows.push({
      type: "file",
      key,
      depth,
      entry,
      open,
      subtitle: withSubtitle ? parentFolderName(entry.path) : undefined,
    });
    if (!open) continue;

    if (project) source.appendProject!(rows, entry, depth + 1, key);
    else appendFolderChildren(rows, source, entry.path, depth + 1, key);
  }
}

export function appendFolderChildren<R>(
  rows: (R | FileRow | NoteRow)[],
  source: FileRowSource<R>,
  path: string,
  depth: number,
  parentKey: string,
  subtitles: Subtitles = "none"
) {
  const children = source.folders[path];
  if (children === undefined) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: "Loading…" });
  else if (children.length === 0) rows.push({ type: "note", key: `${parentKey}:note`, depth, text: source.emptyText });
  else appendEntryRows(rows, source, children, depth, parentKey, subtitles);
}
