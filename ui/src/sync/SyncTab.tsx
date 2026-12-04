/**
 * Settings > Sync: what leads Loom's tempo and transport. Internal (the
 * project's own tempo map), Ableton Link, or an external MIDI clock. One
 * source at a time; see Source/Sync/ExternalSync.h for the behavior.
 * Machine-level (AppSettings), like the rest of Settings.
 */
import { useEffect, useState } from "react";
import { useGraphStore } from "@/store";
import { Select } from "@/lib/Select";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { Switch } from "@/lib/Switch";
import type { SyncSource, ExternalSyncState } from "@/bridge";
import { useSyncStore } from "./syncStore";

const SOURCE_OPTIONS: { value: SyncSource; label: string }[] = [
  { value: "internal", label: "Internal" },
  { value: "link", label: "Ableton Link" },
  { value: "midiClock", label: "External MIDI clock" },
];

function LinkStatus({ state }: { state: ExternalSyncState }) {
  const peers = state.linkPeers === 1 ? "1 peer" : `${state.linkPeers} peers`;
  return (
    <div className={`status-banner status-banner--compact ${state.linkPeers > 0 ? "status-banner--ok" : "status-banner--warn"}`}>
      {state.linkPeers > 0 ? `Connected, ${peers}` : "No other Link apps on the network yet"}
      {state.tempo > 0 && ` · ${state.tempo.toFixed(2)} BPM`}
      {state.linkPlaying && " · playing"}
    </div>
  );
}

function MidiClockStatus({ state, hasDevice }: { state: ExternalSyncState; hasDevice: boolean }) {
  if (!hasDevice) return <div className="status-banner status-banner--compact status-banner--warn">Pick the device the clock comes from.</div>;
  if (!state.midiInputOpen)
    return (
      <div className="status-banner status-banner--compact status-banner--error">
        The device is not open. It may be unplugged or in use by another app.
      </div>
    );
  if (!state.midiReceiving)
    return <div className="status-banner status-banner--compact status-banner--warn">Waiting for clock…</div>;
  return (
    <div className="status-banner status-banner--compact status-banner--ok">
      Receiving clock · {state.tempo.toFixed(2)} BPM · {state.midiRunning ? "running" : "stopped"}
    </div>
  );
}

export function SyncTab() {
  const settings = useSyncStore((s) => s.settings);
  const state = useSyncStore((s) => s.state);
  const fetchSettings = useSyncStore((s) => s.fetchSettings);
  const updateSettings = useSyncStore((s) => s.updateSettings);
  const midiDeviceOptions = useGraphStore((s) => s.midiDeviceOptions);
  const fetchMidiDeviceOptions = useGraphStore((s) => s.fetchMidiDeviceOptions);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    void fetchSettings();
    void fetchMidiDeviceOptions();
  }, [fetchSettings, fetchMidiDeviceOptions]);

  async function apply(patch: Parameters<typeof updateSettings>[0]) {
    const result = await updateSettings(patch);
    setError(result.ok ? null : "Could not open that MIDI device. It may be in use by another app.");
  }

  if (!settings || !state) return <div className="settings-dialog__placeholder">Loading…</div>;

  const devices = midiDeviceOptions?.devices ?? [];

  return (
    <div className="settings-dialog__stack">
      <div>
        <label className="settings-dialog__field-label">
          <span>Sync source</span>
          <Select
            className="settings-dialog__meter-select"
            options={SOURCE_OPTIONS}
            value={settings.source}
            onChange={(source) => void apply({ source })}
          />
        </label>
        <p className="settings-dialog__hint">
          Internal plays the project&apos;s own tempo. Link and MIDI clock take the tempo from outside while they lead.
          The project tempo stays as it is and comes back when you switch to Internal.
        </p>
      </div>

      {settings.source === "link" && (
        <div className="settings-dialog__divider-block">
          <LinkStatus state={state} />
          <label className="settings-dialog__field-label">
            <span>Start/Stop sync</span>
            <Switch checked={settings.linkStartStopSync} onChange={(v) => void apply({ linkStartStopSync: v })} />
          </label>
          <p className="settings-dialog__hint">
            Play and Stop are shared with other Link apps that have it on. Play waits for the session&apos;s next bar
            line. Changing the tempo here changes it for the whole session.
          </p>
        </div>
      )}

      {settings.source === "midiClock" && (
        <div className="settings-dialog__divider-block">
          <div>
            <label className="settings-dialog__label">Clock input</label>
            <SearchableSelect
              className="settings-dialog__field-control"
              value={settings.midiClockInput}
              options={[{ value: "", label: "None" }, ...devices.map((d) => ({ value: d.identifier, label: d.name }))]}
              onChange={(id) => void apply({ midiClockInput: id })}
            />
          </div>
          <MidiClockStatus state={state} hasDevice={settings.midiClockInput !== ""} />
          <p className="settings-dialog__hint">
            Follows the clock&apos;s tempo, Start, Continue, Stop and song position. The loop and the song end are
            ignored while it leads: the other device owns the position.
          </p>
        </div>
      )}

      {error && <div className="status-banner status-banner--error">{error}</div>}
    </div>
  );
}
