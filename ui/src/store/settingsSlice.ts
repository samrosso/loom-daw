// App settings: audio/MIDI devices, general and visual settings, meter
// intensity, grid snap and minimap.

import * as bridge from "@/bridge";
import type {
  AudioDeviceOptions,
  AudioDeviceSettings,
  GeneralSettings,
  VisualSettings,
  MidiDeviceOptions,
} from "@/types";
import type { StoreSet, StoreGet } from "./storeTypes";
import { applyAccentHue, DEFAULT_ACCENT_HUE } from "@/lib/theme";

export interface SettingsSlice {
  // The canvas wire visualizer's intensity multiplier (0..2, default 1) —
  // see LevelEdge.tsx, which reads this directly rather than the raw level
  // alone. Fetched once at app mount (App.tsx), not just when Settings opens
  // like pluginFolders/availablePlugins, since the canvas needs the current
  // value immediately, not only after the user has opened the panel.
  meterIntensity: number;

  // Whether the canvas Signal Field background (signalField/SignalField.tsx)
  // renders at all, Settings.tsx's "Visual" tab checkbox. Part of
  // VisualSettings, so it persists in AppSettings and is fetched at mount
  // with the rest; written through setVisualSettings. Defaults to on.
  // SignalField reuses meterIntensity above as its own brightness scale
  // rather than getting a second slider: the two effects shouldn't double
  // up on separate intensity knobs for one "wire activity" preference.
  signalFieldEnabled: boolean;

  // Settings > Visual: stop the live node visuals when the canvas is zoomed
  // far out (live/overlay/LiveOverlay.ts). Persisted, defaults to on.
  stillWhenZoomedOut: boolean;

  // Audio output/driver settings (Settings.tsx's "Audio" section). Null
  // until the Settings dialog first fetches them — nothing else in the app
  // reads these, unlike meterIntensity, so there's no need to fetch at
  // mount. audioDeviceOptions is the catalogue (driver types + whichever
  // type is current's device names/rates/buffer sizes); audioDeviceSettings
  // is the live, actually-open setup.
  audioDeviceOptions: AudioDeviceOptions | null;
  audioDeviceSettings: AudioDeviceSettings | null;

  // M-MIDI.2: MIDI input device selection (Settings.tsx's "MIDI" section).
  // Same "null until the Settings dialog first fetches it" shape as
  // audioDeviceOptions/audioDeviceSettings above — nothing else in the app
  // reads this.
  midiDeviceOptions: MidiDeviceOptions | null;

  // Settings.tsx's "General" tab — default tempo for new projects, and
  // autosave. Same "null until the Settings dialog first fetches it" shape
  // as audioDeviceOptions/audioDeviceSettings above.
  generalSettings: GeneralSettings | null;

  // Grid-snap toggle (the toolbar's magnet button, Canvas.tsx's
  // TransportControls): purely client-side, drives ReactFlow's own
  // snapToGrid/snapGrid props so dragging snaps live — no bridge call, no
  // persistence, matches the fresh-launch-defaults-off shape of other
  // per-session UI toggles here.
  snapToGridEnabled: boolean;
  toggleSnapToGrid: () => void;
  // Minimap visibility (the toggle button in Canvas.tsx's bottom-left
  // Controls, and Settings > Visual). Persisted in AppSettings, so a
  // relaunch keeps it; defaults to shown.
  minimapVisible: boolean;
  toggleMinimap: () => void;
  // Settings > Visual's other two persisted values (VisualSettings in
  // types.ts). Fetched at mount like meterIntensity, since the canvas and
  // the zoom shortcuts need them before Settings is ever opened. The
  // defaults match AppSettings' own, so nothing jumps before the fetch.
  pageZoom: number;
  canvasGridVisible: boolean;
  // Settings > Visual's accent hue (lib/theme.ts). Every change also writes
  // it on the document root; components that paint the accent on a canvas
  // read this so they repaint.
  accentHue: number;
  fetchVisualSettings: () => Promise<void>;
  // Optimistic patch, then the backend's clamped result.
  setVisualSettings: (settings: Partial<VisualSettings>) => Promise<void>;
  fetchMeterIntensity: () => Promise<void>;
  setMeterIntensity: (value: number) => Promise<void>;

  // Settings.tsx's "General" tab. setGeneralSettings takes a partial update
  // (only the fields the caller is actually changing) and stores the full
  // resulting settings the backend returns — same "not optimistic, reflect
  // what actually happened" shape setAudioDeviceSettings below uses, since
  // every numeric field here is clamped server-side.
  fetchGeneralSettings: () => Promise<void>;
  setGeneralSettings: (settings: Partial<GeneralSettings>) => Promise<void>;

  fetchAudioDeviceOptions: () => Promise<void>;
  fetchAudioDeviceSettings: () => Promise<void>;
  // Applies a partial device change immediately (see bridge.setAudioDeviceSettings)
  // and re-fetches both options and settings afterward — not optimistic, since a
  // device open can fail or JUCE can clamp a requested value, and the panel needs
  // to reflect what actually happened, not the request. Returns the result so
  // Settings.tsx can show an error message on failure.
  setAudioDeviceSettings: (
    settings: Partial<
      Pick<
        AudioDeviceSettings,
        | "deviceType"
        | "outputDeviceName"
        | "inputDeviceName"
        | "sampleRate"
        | "bufferSize"
        | "modulationBlockSize"
        | "audioThreads"
      >
    >,
  ) => Promise<{ ok: boolean; error?: string }>;

  // M-MIDI.2: Settings.tsx's "MIDI" tab — same "not optimistic, re-fetch
  // and reflect what actually happened" shape as setAudioDeviceSettings
  // just above, since opening a device can fail.
  fetchMidiDeviceOptions: () => Promise<void>;
  setMidiInputDevice: (identifier: string) => Promise<{ ok: boolean; error?: string }>;
}

function applyVisualSettings(set: StoreSet, v: VisualSettings) {
  const accentHue = v.accentHue ?? DEFAULT_ACCENT_HUE;
  applyAccentHue(accentHue);
  set({
    pageZoom: v.pageZoom,
    canvasGridVisible: v.canvasGridVisible,
    minimapVisible: v.minimapVisible,
    signalFieldEnabled: v.signalFieldEnabled,
    stillWhenZoomedOut: v.stillWhenZoomedOut ?? true,
    accentHue,
  });
}

export const createSettingsSlice = (set: StoreSet, get: StoreGet): SettingsSlice => ({
  meterIntensity: 1,
  signalFieldEnabled: true,
  stillWhenZoomedOut: true,
  generalSettings: null,
  audioDeviceOptions: null,
  audioDeviceSettings: null,
  midiDeviceOptions: null,
  snapToGridEnabled: false,
  minimapVisible: true,
  pageZoom: 1,
  canvasGridVisible: true,
  accentHue: DEFAULT_ACCENT_HUE,

  toggleSnapToGrid: () => set((s) => ({ snapToGridEnabled: !s.snapToGridEnabled })),
  toggleMinimap: () => void get().setVisualSettings({ minimapVisible: !get().minimapVisible }),

  fetchVisualSettings: async () => {
    applyVisualSettings(set, await bridge.getVisualSettings());
  },

  setVisualSettings: async (settings) => {
    set(settings);
    if (settings.accentHue !== undefined) applyAccentHue(settings.accentHue);
    applyVisualSettings(set, await bridge.setVisualSettings(settings));
  },

  fetchMeterIntensity: async () => {
    const value = await bridge.getMeterIntensity();
    set({ meterIntensity: value });
  },

  setMeterIntensity: async (value) => {
    // Optimistic local patch first - the canvas should react to the slider
    // immediately, not wait on a round trip for something this frequent.
    set({ meterIntensity: value });
    await bridge.setMeterIntensity(value);
  },


  fetchGeneralSettings: async () => {
    const settings = await bridge.getGeneralSettings();
    set({ generalSettings: settings });
  },

  setGeneralSettings: async (settings) => {
    // Not optimistic: every field is clamped server-side (see AppSettings::
    // setDefaultTempo/setAutosaveIntervalMinutes), so the panel should show
    // what the backend actually stored, same rationale setAudioDeviceSettings
    // below uses.
    const result = await bridge.setGeneralSettings(settings);
    set({ generalSettings: result });
  },

  fetchAudioDeviceOptions: async () => {
    const options = await bridge.getAudioDeviceOptions();
    set({ audioDeviceOptions: options });
  },

  fetchAudioDeviceSettings: async () => {
    const settings = await bridge.getAudioDeviceSettings();
    set({ audioDeviceSettings: settings });
  },

  setAudioDeviceSettings: async (settings) => {
    const result = await bridge.setAudioDeviceSettings(settings);
    // Not optimistic: a device open can fail, or JUCE can clamp a requested
    // rate/buffer size, so re-fetch both slices to reflect what actually
    // happened rather than the request. Options are re-fetched too since a
    // driver-type switch changes which device names/rates are even valid.
    await get().fetchAudioDeviceSettings();
    await get().fetchAudioDeviceOptions();
    return result;
  },

  fetchMidiDeviceOptions: async () => {
    const options = await bridge.getMidiDeviceOptions();
    set({ midiDeviceOptions: options });
  },

  setMidiInputDevice: async (identifier) => {
    const result = await bridge.setMidiInputDevice(identifier);
    // Not optimistic, same rationale setAudioDeviceSettings above uses — a
    // device open can fail (e.g. already claimed, or since unplugged).
    await get().fetchMidiDeviceOptions();
    return result;
  },
});
