// Files and projects: browser folders, search, sample loading and
// preview, MIDI/project import, and save/load/new project.

import * as bridge from "@/bridge";
import type {
  FileBrowserEntry,
  FileSearchResult,
  ProjectContentItem,
  SampleWaveformWindow,
} from "@/types";
import { applySelection, applyGraphDelta, nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface FilesSlice {
  // File folders (Settings) — same shape as the plugin-folder trio
  // immediately above.
  fileFolders: string[];
  fetchFileFolders: () => Promise<void>;
  setFileFolders: (folders: string[]) => Promise<void>;
  browseFileFolder: () => Promise<string | null>;
  // The Files tab and the Sampler node's picker: lists one folder's contents
  // on demand (no catalogue, no store state to hold — the result is returned
  // straight to the caller, same "thin passthrough" shape as previewSample
  // below). `audioOnly` is the picker's filter.
  listFileFolder: (path: string, audioOnly?: boolean) => Promise<FileBrowserEntry[]>;
  // Same passthrough shape, see their bridge.ts comments.
  searchFiles: (query: string) => Promise<FileSearchResult>;
  listProjectContents: (path: string) => Promise<ProjectContentItem[] | null>;
  // A MIDI file dropped from the Files tab. Returns the new node id, or 0 on
  // failure (surfaced via lastError). Same shape as addNodeFromPreset.
  addPianoRollFromMidi: (path: string, position: { x: number; y: number }) => Promise<number>;
  // Nodes dropped out of a .loomproj in the Files tab. Returns the new
  // top-level ids, selected, or [] on failure (surfaced via lastError).
  importProjectNodes: (projectPath: string, ids: number[], position: { x: number; y: number }) => Promise<number[]>;
  // No refresh() on either of these — a preview never touches graph state.
  previewSample: (path: string, startSeconds?: number) => Promise<void>;
  stopPreviewSample: () => Promise<void>;
  // Favorites: stars/unstars a file or folder. Same thin
  // passthrough shape as listFileFolder above (no store state to patch —
  // SamplePicker owns its own `entries` and re-lists the current path
  // itself after this resolves, to pick up both the flag and the picker's
  // virtual "Favorites" folder appearing/disappearing at the root).
  setFileFavorite: (path: string, favorite: boolean) => Promise<void>;

  // M8, §7
  // saveAs: always browse. Plain save writes over the current file.
  saveProject: (saveAs?: boolean) => Promise<void>;
  loadProject: () => Promise<void>;
  // File > New Project — see MenuBar.tsx's own File menu entry.
  newProject: () => Promise<void>;
  // File > Examples: loads one compiled-in example, untitled. MenuBar.tsx
  // asks about unsaved changes first.
  openExample: (name: string) => Promise<void>;

  // M10 polish: Sampler — same local-loading-flag pattern as `instantiating`
  // for instantiatePlugin's own bounded blocking call (here: the native file
  // chooser + a synchronous decode).
  loadingSample: Record<number, boolean>;
  loadSample: (nodeId: number) => Promise<void>;
  // The catalogue-driven counterpart to loadSample — same loadingSample
  // busy-flag, no native chooser involved.
  loadSampleAtPath: (nodeId: number, path: string, joinNodeAdd?: boolean) => Promise<void>;
  // Zoom-aware windowed waveform peaks: no store state of its own, same
  // "thin passthrough" shape as listFileFolder/previewSample above — the
  // result goes straight to the caller's own cache (SamplerWaveform's local
  // component state; audioLoopShared.ts's module-level per-window cache for
  // AudioLoop), never cached here. See bridge.getSampleWaveformWindow's own
  // comment for the full contract.
  getSampleWaveformWindow: (
    path: string,
    startSeconds: number,
    endSeconds: number,
    buckets: number,
  ) => Promise<SampleWaveformWindow>;
}

export const createFilesSlice = (set: StoreSet, get: StoreGet): FilesSlice => ({
  fileFolders: [],
  loadingSample: {},
  fetchFileFolders: async () => {
    const folders = await bridge.getFileFolders();
    set({ fileFolders: folders });
  },

  setFileFolders: async (folders) => {
    await bridge.setFileFolders(folders);
    set({ fileFolders: folders });
  },

  browseFileFolder: async () => bridge.browseFileFolder(),

  listFileFolder: async (path, audioOnly = false) => bridge.listFileFolder(path, audioOnly),

  searchFiles: async (query) => bridge.searchFiles(query),

  listProjectContents: async (path) => bridge.listProjectContents(path),

  addPianoRollFromMidi: async (path, position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const delta = await bridge.addPianoRollFromMidi(path, position.x, position.y, parentGroupId);
    if (!delta || typeof delta === "number" || !delta.newNodeId) {
      set({ lastError: "Failed to read the MIDI file — it may be corrupt or hold no notes." });
      return 0;
    }
    const { nodes, edges } = get();
    const patched = applyGraphDelta(delta, nodes, edges);
    set({
      nodes: patched.nodes,
      edges: patched.edges,
      canUndo: delta.canUndo,
      canRedo: delta.canRedo,
      tempo: delta.tempo,
      isPlaying: delta.isPlaying,
    });
    return delta.newNodeId;
  },

  importProjectNodes: async (projectPath, ids, position) => {
    const stack = get().groupViewStack;
    const parentGroupId = stack.length > 0 ? stack[stack.length - 1] : 0;
    const result = await bridge.importProjectNodes(projectPath, ids, position.x, position.y, parentGroupId);
    if (!result || result.newNodeIds.length === 0) {
      set({ lastError: "Failed to copy from that project — the file may have moved or changed." });
      return [];
    }
    // Same patch-in-and-select shape as duplicateNodes.
    const { nodes, edges } = get();
    const patched = applyGraphDelta(result, nodes, edges);
    const newIdStrings = new Set(result.newNodeIds.map(String));
    set({
      nodes: applySelection(patched.nodes, (n) => newIdStrings.has(n.id)),
      edges: patched.edges,
      canUndo: result.canUndo,
      canRedo: result.canRedo,
      tempo: result.tempo,
      isPlaying: result.isPlaying,
    });
    return result.newNodeIds;
  },

  previewSample: async (path, startSeconds = 0) => {
    await bridge.previewSample(path, startSeconds);
  },

  stopPreviewSample: async () => {
    await bridge.stopPreviewSample();
  },

  setFileFavorite: async (path, favorite) => {
    await bridge.setFileFavorite(path, favorite);
  },

  saveProject: async (saveAs = false) => {
    const ok = await bridge.saveProject(saveAs);
    if (!ok) set({ lastError: "Save cancelled or failed." });
  },

  loadProject: async () => {
    const ok = await bridge.loadProject();
    if (!ok) {
      set({ lastError: "Open cancelled or failed to load — the current project is unchanged." });
      return;
    }
    await get().refresh();
    // Closes the splash ProjectBridge opened for this load.
    void bridge.frontendReady();
    // See undo()'s own comment on why this needs an explicit refetch.
    void get().fetchMidiMappings();
  },

  newProject: async () => {
    await bridge.newProject();
    await get().refresh();
    void get().fetchMidiMappings();
  },

  openExample: async (name) => {
    const ok = await bridge.openExample(name);
    if (!ok) {
      set({ lastError: `Could not open the example ${name}. The current project is unchanged.` });
      return;
    }
    await get().refresh();
    void bridge.frontendReady();
    void get().fetchMidiMappings();
  },

  loadSample: async (nodeId) => {
    set((s) => ({ loadingSample: { ...s.loadingSample, [nodeId]: true } }));
    try {
      // NodePatch, not refresh(): only this Sampler's file fields change.
      const patch = await bridge.loadSample(nodeId);
      if (!patch) {
        set({ lastError: "Failed to load the sample — cancelled, or an unreadable file." });
        return;
      }
      set((s) => nodePatchState(patch, s.nodes, s.edges));
    } finally {
      set((s) => ({ loadingSample: { ...s.loadingSample, [nodeId]: false } }));
    }
  },

  loadSampleAtPath: async (nodeId, path, joinNodeAdd = false) => {
    set((s) => ({ loadingSample: { ...s.loadingSample, [nodeId]: true } }));
    try {
      const patch = await bridge.loadSampleAtPath(nodeId, path, joinNodeAdd);
      if (!patch) {
        set({ lastError: "Failed to load the sample — the file may no longer exist." });
        return;
      }
      set((s) => nodePatchState(patch, s.nodes, s.edges));
    } finally {
      set((s) => ({ loadingSample: { ...s.loadingSample, [nodeId]: false } }));
    }
  },

  getSampleWaveformWindow: async (path, startSeconds, endSeconds, buckets) =>
    bridge.getSampleWaveformWindow(path, startSeconds, endSeconds, buckets),
});
