// App settings: devices, general, visual, grid snap, minimap.

import * as bridge from "@/bridge";
import type {
  AudioDeviceOptions,
  AudioDeviceSettings,
  ControlApiState,
  GeneralSettings,
  VisualSettings,
  MidiDeviceOptions,
} from "@/types";
import type { StoreSet, StoreGet } from "./storeTypes";
import { applyAccentHue, DEFAULT_ACCENT_HUE } from "@/lib/theme";

export interface SettingsSlice {
  // Wire intensity, 0..2. Fetched at mount for the canvas.
  meterIntensity: number;

  // Signal Field background. It reuses meterIntensity for brightness.
  signalFieldEnabled: boolean;

  // Pause live visuals when zoomed far out.
  stillWhenZoomedOut: boolean;

  // Null until Settings first fetches them.
  audioDeviceOptions: AudioDeviceOptions | null;
  audioDeviceSettings: AudioDeviceSettings | null;

  // Null until Settings first fetches it.
  midiDeviceOptions: MidiDeviceOptions | null;

  // Null until Settings first fetches it.
  generalSettings: GeneralSettings | null;

  // Grid snap: client only, not persisted.
  snapToGridEnabled: boolean;
  toggleSnapToGrid: () => void;
  // Minimap visibility, persisted.
  minimapVisible: boolean;
  toggleMinimap: () => void;
  // Fetched at mount. Defaults match AppSettings.
  pageZoom: number;
  canvasGridVisible: boolean;
  // Accent hue. Canvas painters read it to repaint.
  accentHue: number;
  fetchVisualSettings: () => Promise<void>;
  // Optimistic, then the backend's clamped result.
  setVisualSettings: (settings: Partial<VisualSettings>) => Promise<void>;
  fetchMeterIntensity: () => Promise<void>;
  setMeterIntensity: (value: number) => Promise<void>;

  // Not optimistic: the backend clamps values.
  fetchGeneralSettings: () => Promise<void>;
  setGeneralSettings: (settings: Partial<GeneralSettings>) => Promise<void>;

  fetchAudioDeviceOptions: () => Promise<void>;
  fetchAudioDeviceSettings: () => Promise<void>;
  // Not optimistic: opening can fail or be clamped.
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

  // Not optimistic: opening a device can fail.
  fetchMidiDeviceOptions: () => Promise<void>;
  setMidiInputDevice: (identifier: string) => Promise<{ ok: boolean; error?: string }>;

  // Null until fetched. Kept live by the control-api-state push.
  controlApi: ControlApiState | null;
  fetchControlApi: () => Promise<void>;
  setControlApiEnabled: (enabled: boolean) => Promise<void>;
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
    // Optimistic: the canvas reacts at once.
    set({ meterIntensity: value });
    await bridge.setMeterIntensity(value);
  },


  fetchGeneralSettings: async () => {
    const settings = await bridge.getGeneralSettings();
    set({ generalSettings: settings });
  },

  setGeneralSettings: async (settings) => {
    // Show what the backend actually stored.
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
    // Refetch both: a driver switch changes valid options.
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
    // A device open can fail.
    await get().fetchMidiDeviceOptions();
    return result;
  },

  controlApi: null,

  fetchControlApi: async () => {
    set({ controlApi: await bridge.getControlApiState() });
  },

  setControlApiEnabled: async (enabled) => {
    set({ controlApi: await bridge.setControlApiEnabled(enabled) });
  },
});
