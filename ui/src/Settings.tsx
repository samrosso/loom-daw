/**
 * App-level Settings dialog, one tab per area.
 * Each tab fetches its data when first opened.
 * Machine-level, except General's time signature.
 */
import { useEffect, useState } from "react";
import { PanelDialog, PanelDialogClose } from "@/lib/PanelDialog";
import * as Tabs from "@radix-ui/react-tabs";
import { useGraphStore } from "@/store";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { Select } from "@/lib/Select";
import { setBaseMeter, setMeterRowShown } from "@/arrangement/arrangementMath";
import { ARRANGEMENT_LIMITS, PAGE_ZOOM_STEPS } from "@/types";
import { Switch } from "@/lib/Switch";
import { ACCENT_PRESETS } from "@/lib/theme";
import { SyncTab } from "@/sync/SyncTab";
import { TabStrip, type TabItem } from "@/lib/TabStrip";
import { onAudioDeviceChanged } from "@/bridge";

type SettingsTab = "general" | "visual" | "audio" | "midi" | "sync" | "plugins" | "files";
const SETTINGS_TABS: TabItem<SettingsTab>[] = [
  { id: "general", label: "General" },
  { id: "visual", label: "Visual" },
  { id: "audio", label: "Audio" },
  { id: "midi", label: "MIDI" },
  { id: "sync", label: "Sync" },
  { id: "plugins", label: "Plugins" },
  { id: "files", label: "Files" },
];

function FolderList({
  folders,
  onRemove,
  onAdd,
}: {
  folders: string[];
  onRemove: (folder: string) => void;
  onAdd: () => void;
}) {
  return (
    <>
      <div className="settings-folder-list">
        {folders.length === 0 && (
          <div className="settings-dialog__placeholder">
            No folders configured yet.
          </div>
        )}
        {folders.map((folder) => (
          <div
            key={folder}
            className="settings-folder-list__row"
          >
            <span className="truncate-fill settings-folder-list__name" title={folder}>
              {folder}
            </span>
            <button
              type="button"
              onClick={() => onRemove(folder)}
              className="settings-folder-list__remove"
              title="Remove this folder"
            >
              ✕
            </button>
          </div>
        ))}
      </div>

      <button
        type="button"
        onClick={onAdd}
        className="panel-button settings-folder-list__add"
      >
        Add Folder…
      </button>
    </>
  );
}

const NUMERATOR_OPTIONS = Array.from({ length: ARRANGEMENT_LIMITS.maxNumerator }, (_, i) => ({
  value: i + 1,
  label: `${i + 1}`,
}));

const DENOMINATOR_OPTIONS = ARRANGEMENT_LIMITS.denominators.map((d) => ({ value: d as number, label: `${d}` }));

// Bar 1's time signature belongs to the project.
// It saves and undoes as an arrangement edit.
function TimeSignatureSetting() {
  const arrangement = useGraphStore((s) => s.arrangement);
  const commitArrangement = useGraphStore((s) => s.commitArrangement);
  const changes = arrangement.meterChanges.length;

  return (
    <div>
      <div className="settings-dialog__field-label">
        <span>Time signature</span>
        <span className="settings-dialog__meter">
          <Select
            className="settings-dialog__meter-select"
            options={NUMERATOR_OPTIONS}
            value={arrangement.beatsPerBar}
            onChange={(v) => void commitArrangement(setBaseMeter(arrangement, v, arrangement.beatUnit))}
            title="Beats per bar"
          />
          <span className="settings-dialog__meter-slash">/</span>
          <Select
            className="settings-dialog__meter-select"
            options={DENOMINATOR_OPTIONS}
            value={arrangement.beatUnit}
            onChange={(v) => void commitArrangement(setBaseMeter(arrangement, arrangement.beatsPerBar, v))}
            title="Note value of one beat"
          />
        </span>
      </div>
      <p className="settings-dialog__hint">
        Bar 1 of the open project, saved with it.
        {changes > 0 &&
          ` The song changes it ${changes} ${changes === 1 ? "time" : "times"}: see the Arrangement panel.`}
      </p>
      <label className="settings-dialog__field-label settings-dialog__sub-field">
        <span>Show the time signature row in the Arrangement panel</span>
        <Switch checked={arrangement.meterRowShown} onChange={(v) => void commitArrangement(setMeterRowShown(arrangement, v))} />
      </label>
      <p className="settings-dialog__hint">Hiding the row removes its time signature changes.</p>
    </div>
  );
}

function GeneralTab() {
  const generalSettings = useGraphStore((s) => s.generalSettings);
  const fetchGeneralSettings = useGraphStore((s) => s.fetchGeneralSettings);
  const setGeneralSettings = useGraphStore((s) => s.setGeneralSettings);

  useEffect(() => {
    void fetchGeneralSettings();
  }, [fetchGeneralSettings]);

  if (!generalSettings) {
    return (
      <div className="settings-dialog__placeholder">
        Loading…
      </div>
    );
  }

  return (
    <div className="settings-dialog__stack">
      <TimeSignatureSetting />

      <div className="settings-dialog__divider-block">
        <label htmlFor="default-tempo" className="settings-dialog__field-label">
          <span>Default tempo for new projects</span>
          <span className="settings-dialog__field-value">{generalSettings.defaultTempo.toFixed(1)} BPM</span>
        </label>
        <input
          id="default-tempo"
          type="range"
          min={20}
          max={300}
          step={0.5}
          value={generalSettings.defaultTempo}
          onChange={(e) => void setGeneralSettings({ defaultTempo: Number(e.target.value) })}
          className="settings-dialog__range"
        />
        <p className="settings-dialog__hint">
          Only applies to a brand new project — doesn't change the tempo of the project you have open.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Autosave</span>
          <Switch checked={generalSettings.autosaveEnabled} onChange={(v) => void setGeneralSettings({ autosaveEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          Periodically re-saves the current project file. Only takes effect once you've saved or opened a project at
          least once — nothing to autosave into before that.
        </p>

        {generalSettings.autosaveEnabled && (
          <div className="settings-dialog__sub-field">
            <label htmlFor="autosave-interval" className="settings-dialog__field-label">
              <span>Autosave interval</span>
              <span className="settings-dialog__field-value">{generalSettings.autosaveIntervalMinutes} min</span>
            </label>
            <input
              id="autosave-interval"
              type="range"
              min={1}
              max={60}
              step={1}
              value={generalSettings.autosaveIntervalMinutes}
              onChange={(e) => void setGeneralSettings({ autosaveIntervalMinutes: Number(e.target.value) })}
              className="settings-dialog__range"
            />
          </div>
        )}
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>New modulation cables are unipolar</span>
          <Switch
            checked={generalSettings.defaultModulationUnipolar}
            onChange={(v) => void setGeneralSettings({ defaultModulationUnipolar: v })}
          />
        </label>
        <p className="settings-dialog__hint">
          Off means bipolar. Only applies to cables you connect from now on. Alt+click a depth knob to flip one.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Debug log file</span>
          <Switch checked={generalSettings.debugLoggingEnabled} onChange={(v) => void setGeneralSettings({ debugLoggingEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          Writes loom.log next to the app for troubleshooting. Turning this off saves a little performance.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Debug info</span>
          <Switch checked={generalSettings.debugInfoEnabled} onChange={(v) => void setGeneralSettings({ debugInfoEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          Shows a live readout above the canvas minimap: frame rate, audio CPU and dropouts, device buffer and latency,
          node and edge counts, render threads, and how long the UI's own update loop is taking.
        </p>
      </div>

      {generalSettings.debugInfoEnabled && (
        <div className="settings-dialog__divider-block">
          <label className="settings-dialog__field-label">
            <span>Legacy graph renderer</span>
            <Switch checked={generalSettings.legacyGraphRendererEnabled} onChange={(v) => void setGeneralSettings({ legacyGraphRendererEnabled: v })} />
          </label>
          <p className="settings-dialog__hint">
            Renders through JUCE&apos;s own single-threaded graph instead of Loom&apos;s renderer, ignoring Audio threads.
            For comparing the two when tracking down a problem.
          </p>
        </div>
      )}

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>High performance power mode while Loom is open</span>
          <Switch checked={generalSettings.highPerformancePowerPlanEnabled} onChange={(v) => void setGeneralSettings({ highPerformancePowerPlanEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          Keeps the CPU at full speed to prevent audio dropouts. Uses more battery.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Open .loomproj files with Loom</span>
          <Switch checked={generalSettings.fileAssociationEnabled} onChange={(v) => void setGeneralSettings({ fileAssociationEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          Double-click a project file in Explorer to open it here. Checked again at every launch, so it follows Loom if
          you move it.
        </p>
      </div>

      <ControlApiSetting />
    </div>
  );
}

function ControlApiSetting() {
  const controlApi = useGraphStore((s) => s.controlApi);
  const setControlApiEnabled = useGraphStore((s) => s.setControlApiEnabled);
  if (!controlApi) return null;

  return (
    <div className="settings-dialog__divider-block">
      <label className="settings-dialog__field-label">
        <span>Control API for scripts and agents</span>
        <Switch
          checked={controlApi.enabled}
          disabled={controlApi.forced}
          onChange={(v) => void setControlApiEnabled(v)}
        />
      </label>
      <p className="settings-dialog__hint">
        Lets programs on this computer drive Loom over a local connection. Only this machine can connect, and only
        with the key Loom writes to {controlApi.discoveryFile}.
        {controlApi.enabled &&
          ` Listening on port ${controlApi.port}, ${controlApi.clients} client${controlApi.clients === 1 ? "" : "s"} connected.`}
        {controlApi.forced && " Kept on by LOOM_CONTROL_API=1."}
      </p>
    </div>
  );
}

// Off-ladder values still show as their own entry.
function pageZoomOptions(current: number) {
  const steps = PAGE_ZOOM_STEPS.some((z) => Math.abs(z - current) < 1e-3)
    ? PAGE_ZOOM_STEPS
    : [...PAGE_ZOOM_STEPS, current].sort((a, b) => a - b);
  return steps.map((z) => ({ value: z, label: `${Math.round(z * 100)}%` }));
}

function VisualTab() {
  const pageZoom = useGraphStore((s) => s.pageZoom);
  const canvasGridVisible = useGraphStore((s) => s.canvasGridVisible);
  const minimapVisible = useGraphStore((s) => s.minimapVisible);
  const setVisualSettings = useGraphStore((s) => s.setVisualSettings);
  const fetchVisualSettings = useGraphStore((s) => s.fetchVisualSettings);
  const signalFieldEnabled = useGraphStore((s) => s.signalFieldEnabled);
  const stillWhenZoomedOut = useGraphStore((s) => s.stillWhenZoomedOut);
  const meterIntensity = useGraphStore((s) => s.meterIntensity);
  const setMeterIntensity = useGraphStore((s) => s.setMeterIntensity);
  const accentHue = useGraphStore((s) => s.accentHue);
  const accentPreset = ACCENT_PRESETS.find((p) => Math.abs(p.hue - accentHue) < 0.5);

  useEffect(() => {
    void fetchVisualSettings();
  }, [fetchVisualSettings]);

  return (
    <div className="settings-dialog__stack">
      <div>
        <div className="settings-dialog__field-label">
          <span>Page zoom</span>
          <Select
            className="settings-dialog__meter-select"
            options={pageZoomOptions(pageZoom)}
            value={pageZoom}
            onChange={(v) => void setVisualSettings({ pageZoom: v })}
          />
        </div>
        <p className="settings-dialog__hint">
          Scales the whole interface. Ctrl+plus and Ctrl+minus step it, Ctrl+0 resets to 100%.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <div className="settings-dialog__field-label">
          <span>Accent color</span>
          <span className="settings-dialog__field-value">
            {accentPreset?.name ?? `Hue ${Math.round(accentHue)}°`}
          </span>
        </div>
        <div className="accent-picker" role="radiogroup" aria-label="Accent color">
          {ACCENT_PRESETS.map((p) => (
            <button
              key={p.name}
              type="button"
              role="radio"
              aria-checked={p === accentPreset}
              title={p.name}
              className={`accent-picker__swatch${p === accentPreset ? " accent-picker__swatch--on" : ""}`}
              style={{ "--swatch-hue": p.hue } as React.CSSProperties}
              onClick={() => void setVisualSettings({ accentHue: p.hue })}
            />
          ))}
        </div>
        <input
          type="range"
          min={0}
          max={359}
          step={1}
          value={Math.round(accentHue)}
          onChange={(e) => void setVisualSettings({ accentHue: Number(e.target.value) })}
          className="accent-picker__hue"
          aria-label="Accent hue"
        />
        <p className="settings-dialog__hint">
          Selection, focus and every switched-on control. Cyan, amber and purple are left out of the swatches: they
          mean audio, MIDI and control.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Canvas grid</span>
          <Switch checked={canvasGridVisible} onChange={(v) => void setVisualSettings({ canvasGridVisible: v })} />
        </label>
        <p className="settings-dialog__hint">
          The dot grid behind the canvas and the Overview. Snapping to the grid works either way.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Minimap</span>
          <Switch checked={minimapVisible} onChange={(v) => void setVisualSettings({ minimapVisible: v })} />
        </label>
        <p className="settings-dialog__hint">
          Same as the button beside the canvas zoom controls. Remembered the next time Loom opens.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Signal Field background</span>
          <Switch checked={signalFieldEnabled} onChange={(v) => void setVisualSettings({ signalFieldEnabled: v })} />
        </label>
        <p className="settings-dialog__hint">
          The animated glow behind the canvas that reacts to cable activity. Turn this off on a lower-end GPU, or if
          you'd rather have a plain background. The wires' own glow is unaffected either way.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label className="settings-dialog__field-label">
          <span>Pause node animations when zoomed out</span>
          <Switch checked={stillWhenZoomedOut} onChange={(v) => void setVisualSettings({ stillWhenZoomedOut: v })} />
        </label>
        <p className="settings-dialog__hint">
          Meters, scopes and other live node visuals stop drawing when the canvas is zoomed far out. Keeps big
          projects smooth. Turn off to keep them moving at every zoom.
        </p>
      </div>

      <div className="settings-dialog__divider-block">
        <label htmlFor="meter-intensity" className="settings-dialog__field-label">
          <span>Wire visualizer intensity</span>
          <span className="settings-dialog__field-value">{meterIntensity.toFixed(1)}×</span>
        </label>
        <input
          id="meter-intensity"
          type="range"
          min={0}
          max={2}
          step={0.1}
          value={meterIntensity}
          onChange={(e) => void setMeterIntensity(Number(e.target.value))}
          className="settings-dialog__range"
        />
        <p className="settings-dialog__hint">How strongly wires and the Signal Field glow with signal level.</p>
      </div>
    </div>
  );
}

function AudioTab() {
  const audioDeviceOptions = useGraphStore((s) => s.audioDeviceOptions);
  const audioDeviceSettings = useGraphStore((s) => s.audioDeviceSettings);
  const fetchAudioDeviceOptions = useGraphStore((s) => s.fetchAudioDeviceOptions);
  const fetchAudioDeviceSettings = useGraphStore((s) => s.fetchAudioDeviceSettings);
  const setAudioDeviceSettings = useGraphStore((s) => s.setAudioDeviceSettings);
  const [audioDeviceError, setAudioDeviceError] = useState<string | null>(null);

  useEffect(() => {
    const refresh = () => {
      void fetchAudioDeviceOptions();
      void fetchAudioDeviceSettings();
    };
    refresh();
    return onAudioDeviceChanged(refresh);
  }, [fetchAudioDeviceOptions, fetchAudioDeviceSettings]);

  async function applyAudioDeviceChange(
    change: Partial<{
      deviceType: string;
      outputDeviceName: string;
      inputDeviceName: string;
      sampleRate: number;
      bufferSize: number;
      modulationBlockSize: number;
      audioThreads: number;
    }>,
  ) {
    const result = await setAudioDeviceSettings(change);
    setAudioDeviceError(result.ok ? null : (result.error ?? "Failed to open device"));
  }

  return (
    <div className="settings-dialog__stack">
      {audioDeviceOptions && audioDeviceSettings ? (
        <div className="settings-dialog__stack--tight">
          <div>
            <label htmlFor="audio-driver-type" className="settings-dialog__label">Driver type</label>
            <SearchableSelect
              id="audio-driver-type"
              className="settings-dialog__field-control"
              value={audioDeviceSettings.deviceType}
              options={audioDeviceOptions.deviceTypes.map((t) => ({ value: t, label: t }))}
              onChange={(deviceType) => void applyAudioDeviceChange({ deviceType })}
            />
          </div>

          <div>
            <label htmlFor="audio-output-device" className="settings-dialog__label">Output device</label>
            <SearchableSelect
              id="audio-output-device"
              className="settings-dialog__field-control"
              value={audioDeviceSettings.outputDeviceName}
              options={audioDeviceOptions.outputDeviceNames.map((n) => ({ value: n, label: n }))}
              onChange={(outputDeviceName) => void applyAudioDeviceChange({ outputDeviceName })}
            />
          </div>

          <div>
            <label htmlFor="audio-input-device" className="settings-dialog__label">Input device</label>
            <SearchableSelect
              id="audio-input-device"
              className="settings-dialog__field-control"
              value={audioDeviceSettings.inputDeviceName}
              options={[
                { value: "", label: "None" },
                ...audioDeviceOptions.inputDeviceNames.map((n) => ({ value: n, label: n })),
              ]}
              onChange={(inputDeviceName) => void applyAudioDeviceChange({ inputDeviceName })}
            />
          </div>

          <div className="settings-dialog__row">
            <div className="settings-dialog__row-item">
              <label htmlFor="audio-sample-rate" className="settings-dialog__label">Sample rate</label>
              <SearchableSelect
                id="audio-sample-rate"
                className="settings-dialog__field-control"
                value={audioDeviceSettings.sampleRate}
                options={audioDeviceOptions.sampleRates.map((r) => ({ value: r, label: `${r} Hz` }))}
                onChange={(sampleRate) => void applyAudioDeviceChange({ sampleRate })}
              />
            </div>
            <div className="settings-dialog__row-item">
              <label htmlFor="audio-buffer-size" className="settings-dialog__label">Buffer size</label>
              <SearchableSelect
                id="audio-buffer-size"
                className="settings-dialog__field-control"
                value={audioDeviceSettings.bufferSize}
                options={audioDeviceOptions.bufferSizes.map((b) => ({ value: b, label: `${b} samples` }))}
                onChange={(bufferSize) => void applyAudioDeviceChange({ bufferSize })}
              />
            </div>
            <div className="settings-dialog__row-item">
              <label htmlFor="audio-modulation-block" className="settings-dialog__label">Modulation block</label>
              <SearchableSelect
                id="audio-modulation-block"
                className="settings-dialog__field-control"
                value={audioDeviceSettings.modulationBlockSize}
                options={audioDeviceOptions.modulationBlockSizes.map((n) => ({
                  value: n,
                  label:
                    n === 0
                      ? "Off (buffer size)"
                      : `${n} samples${
                          audioDeviceSettings.sampleRate > 0
                            ? ` (${((n / audioDeviceSettings.sampleRate) * 1000).toFixed(1)} ms)`
                            : ""
                        }`,
                }))}
                onChange={(modulationBlockSize) => void applyAudioDeviceChange({ modulationBlockSize })}
              />
            </div>
          </div>

          <div>
            <label htmlFor="audio-threads" className="settings-dialog__label">Audio threads</label>
            <SearchableSelect
              id="audio-threads"
              className="settings-dialog__field-control"
              value={audioDeviceSettings.audioThreads}
              options={[
                { value: 0, label: `Auto (${audioDeviceOptions.autoAudioThreads})` },
                { value: 1, label: "Off" },
                ...Array.from({ length: Math.max(0, audioDeviceOptions.maxAudioThreads - 1) }, (_, i) => ({
                  value: i + 2,
                  label: `${i + 2}`,
                })),
              ]}
              onChange={(audioThreads) => void applyAudioDeviceChange({ audioThreads })}
            />
          </div>

          {audioDeviceSettings.isOpen && (
            <div className="audio-tab__latency-row">
              <span>Total processing latency</span>
              <span className="audio-tab__latency-value">
                {audioDeviceSettings.graphLatencySamples} samples
                {audioDeviceSettings.sampleRate > 0 &&
                  ` (${((audioDeviceSettings.graphLatencySamples / audioDeviceSettings.sampleRate) * 1000).toFixed(1)} ms)`}
              </span>
            </div>
          )}

          {!audioDeviceSettings.isOpen && (
            <div className="settings-dialog__dashed-note">
              No audio device is currently open.
            </div>
          )}
          {audioDeviceError && (
            <div className="status-banner status-banner--error">
              {audioDeviceError}
            </div>
          )}
        </div>
      ) : (
        <div className="settings-dialog__placeholder">
          Loading audio devices…
        </div>
      )}
    </div>
  );
}

function MidiTab() {
  const midiDeviceOptions = useGraphStore((s) => s.midiDeviceOptions);
  const fetchMidiDeviceOptions = useGraphStore((s) => s.fetchMidiDeviceOptions);
  const setMidiInputDevice = useGraphStore((s) => s.setMidiInputDevice);
  const [midiDeviceError, setMidiDeviceError] = useState<string | null>(null);

  useEffect(() => {
    void fetchMidiDeviceOptions();
  }, [fetchMidiDeviceOptions]);

  async function changeMidiInputDevice(identifier: string) {
    const result = await setMidiInputDevice(identifier);
    setMidiDeviceError(result.ok ? null : (result.error ?? "Failed to open device"));
  }

  if (!midiDeviceOptions) {
    return (
      <div className="settings-dialog__placeholder">
        Loading MIDI devices…
      </div>
    );
  }

  return (
    <div className="settings-dialog__stack--tight">
      <div>
        <label htmlFor="midi-input-device" className="settings-dialog__label">Input device</label>
        <SearchableSelect
          id="midi-input-device"
          className="settings-dialog__field-control"
          value={midiDeviceOptions.openIdentifier}
          options={[
            { value: "", label: "None" },
            ...midiDeviceOptions.devices.map((d) => ({ value: d.identifier, label: d.name })),
          ]}
          onChange={(identifier) => void changeMidiInputDevice(identifier)}
        />
      </div>

      {midiDeviceOptions.devices.length === 0 && (
        <div className="settings-dialog__dashed-note">
          No MIDI input devices found.
        </div>
      )}
      {!midiDeviceOptions.openIdentifier && midiDeviceOptions.desiredIdentifier && (
        <div className="status-banner status-banner--warn">
          Reconnecting to “{midiDeviceOptions.desiredIdentifier}” — will reopen automatically once it's plugged back
          in.
        </div>
      )}
      {midiDeviceError && (
        <div className="status-banner status-banner--error">
          {midiDeviceError}
        </div>
      )}
      <p className="midi-tab__note">
        Only one MIDI input device is supported at a time. Right-click a knob to map it — manage mappings from the
        MIDI panel (toolbar).
      </p>
    </div>
  );
}

function PluginsTab() {
  const pluginFolders = useGraphStore((s) => s.pluginFolders);
  const availablePlugins = useGraphStore((s) => s.availablePlugins);
  const scanning = useGraphStore((s) => s.scanning);
  const fetchPluginFolders = useGraphStore((s) => s.fetchPluginFolders);
  const setPluginFolders = useGraphStore((s) => s.setPluginFolders);
  const browsePluginFolder = useGraphStore((s) => s.browsePluginFolder);
  const fetchAvailablePlugins = useGraphStore((s) => s.fetchAvailablePlugins);
  const suggestedFolders = useGraphStore((s) => s.suggestedPluginFolders);
  const failedScans = useGraphStore((s) => s.failedPluginScans);
  const fetchPluginScanIssues = useGraphStore((s) => s.fetchPluginScanIssues);
  const retryFailedPluginScans = useGraphStore((s) => s.retryFailedPluginScans);

  useEffect(() => {
    void fetchPluginFolders();
    void fetchAvailablePlugins();
    void fetchPluginScanIssues();
  }, [fetchPluginFolders, fetchAvailablePlugins, fetchPluginScanIssues]);

  async function addFolder() {
    const folder = await browsePluginFolder();
    if (folder && !pluginFolders.includes(folder)) await setPluginFolders([...pluginFolders, folder]);
  }

  async function removeFolder(folder: string) {
    await setPluginFolders(pluginFolders.filter((f) => f !== folder));
  }

  return (
    <div>
      <FolderList folders={pluginFolders} onRemove={(f) => void removeFolder(f)} onAdd={() => void addFolder()} />
      {suggestedFolders.length > 0 && (
        <div className="plugins-tab__suggestions">
          <div className="plugins-tab__label">Standard folders</div>
          {suggestedFolders.map((folder) => (
            <div key={folder} className="settings-folder-list__row">
              <span className="truncate-fill settings-folder-list__name" title={folder}>
                {folder}
              </span>
              <button
                type="button"
                className="panel-button"
                onClick={() => void setPluginFolders([...pluginFolders, folder])}
              >
                Add
              </button>
            </div>
          ))}
        </div>
      )}
      <div className="plugins-tab__status">
        {scanning
          ? `Scanning… ${availablePlugins.length} found so far`
          : `${availablePlugins.length} plugin${availablePlugins.length === 1 ? "" : "s"} available`}
      </div>
      {!scanning && failedScans.length > 0 && (
        <div className="plugins-tab__failed">
          <span
            className="truncate-fill"
            title={failedScans.map((f) => `${f.path}\n  ${f.reason}`).join("\n")}
          >
            {failedScans.length} file{failedScans.length === 1 ? "" : "s"} failed to scan
          </span>
          <button type="button" className="panel-button" onClick={() => void retryFailedPluginScans()}>
            Retry
          </button>
        </div>
      )}
    </div>
  );
}

function FilesTab() {
  const fileFolders = useGraphStore((s) => s.fileFolders);
  const fetchFileFolders = useGraphStore((s) => s.fetchFileFolders);
  const setFileFolders = useGraphStore((s) => s.setFileFolders);
  const browseFileFolder = useGraphStore((s) => s.browseFileFolder);

  useEffect(() => {
    void fetchFileFolders();
  }, [fetchFileFolders]);

  async function addFolder() {
    const folder = await browseFileFolder();
    if (folder && !fileFolders.includes(folder)) await setFileFolders([...fileFolders, folder]);
  }

  async function removeFolder(folder: string) {
    await setFileFolders(fileFolders.filter((f) => f !== folder));
  }

  return (
    <FolderList
      folders={fileFolders}
      onRemove={(f) => void removeFolder(f)}
      onAdd={() => void addFolder()}
    />
  );
}

export function SettingsDialog({ open, onOpenChange }: { open: boolean; onOpenChange: (open: boolean) => void }) {
  const [tab, setTab] = useState<SettingsTab>("general");
  return (
    <PanelDialog
      open={open}
      onOpenChange={onOpenChange}
      title="Settings"
      description="Machine-level preferences — not part of any one project."
      className="settings-dialog__content"
      footer={<PanelDialogClose />}
    >

          <TabStrip
            rootClassName="settings-dialog__tabs-root"
            className="settings-dialog__tabs-list"
            tabs={SETTINGS_TABS}
            value={tab}
            onChange={setTab}
          >
            <Tabs.Content value="general" className="settings-dialog__tab-content">
              <GeneralTab />
            </Tabs.Content>
            <Tabs.Content value="visual" className="settings-dialog__tab-content">
              <VisualTab />
            </Tabs.Content>
            <Tabs.Content value="audio" className="settings-dialog__tab-content">
              <AudioTab />
            </Tabs.Content>
            <Tabs.Content value="midi" className="settings-dialog__tab-content">
              <MidiTab />
            </Tabs.Content>
            <Tabs.Content value="sync" className="settings-dialog__tab-content">
              <SyncTab />
            </Tabs.Content>
            <Tabs.Content value="plugins" className="settings-dialog__tab-content">
              <PluginsTab />
            </Tabs.Content>
            <Tabs.Content value="files" className="settings-dialog__tab-content">
              <FilesTab />
            </Tabs.Content>
          </TabStrip>
    </PanelDialog>
  );
}
