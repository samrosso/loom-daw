// Files, folders, search, samples, imports and projects.

import * as bridge from "@/bridge";
import type {
  FileBrowserEntry,
  FileSearchResult,
  ProjectContentItem,
  SampleWaveformWindow,
} from "@/types";
import { applySelection, applyGraphDelta, nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

// Canvas frames the new graph and drops camera memory.
export const PROJECT_LOADED_EVENT = "loom:project-loaded";

export function announceProjectLoaded(): void {
  window.dispatchEvent(new Event(PROJECT_LOADED_EVENT));
}

// Projects reuse node ids, so drop id-keyed view state.
export function projectViewReset() {
  return { groupViewStack: [] as number[], clipboard: [] as number[], pasteCount: 0 };
}

export interface FilesSlice {
  // File folders from Settings.
  fileFolders: string[];
  fetchFileFolders: () => Promise<void>;
  setFileFolders: (folders: string[]) => Promise<void>;
  browseFileFolder: () => Promise<string | null>;
  // Lists one folder on demand. Nothing is stored.
  listFileFolder: (path: string, audioOnly?: boolean) => Promise<FileBrowserEntry[]>;
  // Passthroughs, see bridge.ts.
  searchFiles: (query: string) => Promise<FileSearchResult>;
  listProjectContents: (path: string) => Promise<ProjectContentItem[] | null>;
  // Returns the new node id, or 0 on failure.
  addPianoRollFromMidi: (path: string, position: { x: number; y: number }) => Promise<number>;
  // Returns the new top-level ids, selected, or [].
  importProjectNodes: (projectPath: string, ids: number[], position: { x: number; y: number }) => Promise<number[]>;
  // Previews never touch graph state.
  previewSample: (path: string, startSeconds?: number) => Promise<void>;
  stopPreviewSample: () => Promise<void>;
  // Stars a file or folder. SamplePicker re-lists afterwards.
  setFileFavorite: (path: string, favorite: boolean) => Promise<void>;

  // saveAs always browses. Plain save overwrites.
  saveProject: (saveAs?: boolean) => Promise<void>;
  loadProject: () => Promise<void>;
  newProject: () => Promise<void>;
  // Loads a compiled-in example. MenuBar asks about changes first.
  openExample: (name: string) => Promise<void>;

  // Covers the native chooser and a synchronous decode.
  loadingSample: Record<number, boolean>;
  loadSample: (nodeId: number) => Promise<void>;
  // loadSample without the file chooser.
  loadSampleAtPath: (nodeId: number, path: string, joinNodeAdd?: boolean) => Promise<void>;
  // Windowed waveform peaks. Callers cache them.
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
    // Patch in and select.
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
    if (!ok) set({ lastError: "Open cancelled — the current project is unchanged." });
  },

  newProject: async () => {
    await bridge.newProject();
    set(projectViewReset());
    await get().refresh();
    announceProjectLoaded();
    void get().fetchMidiMappings();
  },

  openExample: async (name) => {
    const ok = await bridge.openExample(name);
    if (!ok) {
      set({ lastError: `Could not open the example ${name}. The current project is unchanged.` });
      return;
    }
    set(projectViewReset());
    await get().refresh();
    announceProjectLoaded();
    void bridge.frontendReady();
    void get().fetchMidiMappings();
  },

  loadSample: async (nodeId) => {
    set((s) => ({ loadingSample: { ...s.loadingSample, [nodeId]: true } }));
    try {
      // NodePatch: only this Sampler's file fields change.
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
