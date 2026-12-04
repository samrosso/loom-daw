/**
 * File > Export Song… dialog. Picks the range (song end, loop region or
 * custom bars), format (WAV 16/24/32-float, FLAC 16/24), sample rate, tail,
 * normalize and dither, then hands everything to MainComponent::
 * handleExportSong, which opens the native save dialog and renders offline
 * (SongExporter.h). The dialog stays open, and cannot be dismissed, while
 * the render runs: it shows progress and the only way out is Cancel.
 *
 * Same Radix Dialog shell as Settings.tsx/Shortcuts.tsx. Choices are green
 * "selected" chips (purple stays reserved for control and modulation).
 */
import { useEffect, useMemo, useRef, useState, type ReactNode } from "react";
import * as Dialog from "@radix-ui/react-dialog";
import * as bridge from "@/bridge";
import type { SongExportOptions, SongExportResult } from "@/bridge";
import { useGraphStore } from "@/store";
import { chipButtonClass } from "@/lib/buttonStyles";
import {
  barAt,
  barNumberAt,
  beatOfBar,
  buildTempoMap,
  tempoPointsInEffect,
  type MeterSource,
} from "@/arrangement/arrangementMath";
import { Checkbox } from "@/lib/Checkbox";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";

type RangeMode = "song" | "loop" | "custom";
type Format = SongExportOptions["format"];
type BitDepth = SongExportOptions["bitDepth"];

const SAMPLE_RATES = [44100, 48000, 88200, 96000];

function formatDuration(seconds: number): string {
  if (!Number.isFinite(seconds) || seconds <= 0) return "0:00";
  const whole = Math.round(seconds);
  const m = Math.floor(whole / 60);
  const s = whole % 60;
  return `${m}:${s.toString().padStart(2, "0")}`;
}

// A 1-based bar number, fractional allowed, to beats through the meter map.
function beatsOfBarNumber(a: MeterSource, barNumber: number): number {
  const b = Math.max(0, barNumber - 1);
  const whole = Math.floor(b);
  const start = beatOfBar(a, whole);
  return start + (b - whole) * barAt(a, start).beats;
}

function Chips<T extends string | number>({
  options,
  value,
  onChange,
  disabled,
}: {
  options: { value: T; label: string; disabled?: boolean }[];
  value: T;
  onChange: (value: T) => void;
  disabled?: boolean;
}) {
  return (
    <div className="song-export__chips">
      {options.map((o) => (
        <button
          key={String(o.value)}
          type="button"
          disabled={disabled || o.disabled}
          className={chipButtonClass(o.value === value ? "selected" : "neutral", "song-export__chip")}
          onClick={() => onChange(o.value)}
        >
          {o.label}
        </button>
      ))}
    </div>
  );
}

function Field({ label, children }: { label: string; children: ReactNode }) {
  return (
    <div className="song-export__field">
      <span className="song-export__label">{label}</span>
      <div className="song-export__control">{children}</div>
    </div>
  );
}

export function ExportSongDialog({ open, onOpenChange }: { open: boolean; onOpenChange: (open: boolean) => void }) {
  const arrangement = useGraphStore((s) => s.arrangement);
  const tempo = useGraphStore((s) => s.tempo);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const fetchArrangement = useGraphStore((s) => s.fetchArrangement);
  const audioDeviceSettings = useGraphStore((s) => s.audioDeviceSettings);
  const fetchAudioDeviceSettings = useGraphStore((s) => s.fetchAudioDeviceSettings);

  const [rangeMode, setRangeMode] = useState<RangeMode>("song");
  const [startBar, setStartBar] = useState(1);
  const [endBar, setEndBar] = useState(9);
  const [format, setFormat] = useState<Format>("wav");
  const [bitDepth, setBitDepth] = useState<BitDepth>(24);
  const [sampleRate, setSampleRate] = useState(0);
  const [tailSeconds, setTailSeconds] = useState(2);
  const [normalize, setNormalize] = useState(false);
  const [dither, setDither] = useState(true);

  const [running, setRunning] = useState(false);
  const [progress, setProgress] = useState(0);
  const [phase, setPhase] = useState<"render" | "encode">("render");
  const [result, setResult] = useState<SongExportResult | null>(null);
  // Set by the first progress push: tells a dismissed save dialog apart
  // from a render the user cancelled. A ref, since startExport's closure
  // would only ever see the state from the click.
  const renderStarted = useRef(false);

  useEffect(() => {
    if (!open) return;
    setResult(null);
    void fetchArrangement();
    void fetchAudioDeviceSettings();
  }, [open, fetchArrangement, fetchAudioDeviceSettings]);

  useEffect(
    () =>
      bridge.onSongExportProgress((e) => {
        if (!e.active) return;
        renderStarted.current = true;
        setProgress(e.progress);
        setPhase(e.phase);
      }),
    []
  );

  const songEnd = arrangement.songEnd;
  const loopRegion = useMemo(() => {
    const end = arrangement.loopEnd > 0 ? arrangement.loopEnd : songEnd;
    return end > arrangement.loopStart ? { start: arrangement.loopStart, end } : null;
  }, [arrangement.loopStart, arrangement.loopEnd, songEnd]);

  // Fall back to a mode that exists once the arrangement has loaded.
  const effectiveMode: RangeMode =
    rangeMode === "song" && songEnd <= 0 ? "custom" : rangeMode === "loop" && loopRegion === null ? "custom" : rangeMode;

  const range = useMemo(() => {
    if (effectiveMode === "song") return { start: 0, end: songEnd };
    if (effectiveMode === "loop" && loopRegion) return loopRegion;
    return { start: beatsOfBarNumber(arrangement, startBar), end: beatsOfBarNumber(arrangement, endBar) };
  }, [effectiveMode, songEnd, loopRegion, startBar, endBar, arrangement]);

  // The tempo map the render plays, the same one the transport does.
  const tempoMap = useMemo(
    () => buildTempoMap(tempo, tempoPointsInEffect(arrangement, liveMode)),
    [tempo, arrangement, liveMode]
  );
  const rangeValid = range.end > range.start && range.start >= 0;
  const rangeSeconds = rangeValid ? tempoMap.secondsAt(range.end) - tempoMap.secondsAt(range.start) : 0;
  const effectiveBitDepth: BitDepth = format === "flac" && bitDepth === 32 ? 24 : bitDepth;
  const deviceRate = audioDeviceSettings?.sampleRate ?? 0;

  async function startExport() {
    renderStarted.current = false;
    setResult(null);
    setProgress(0);
    setPhase("render");
    setRunning(true);
    try {
      const r = await bridge.exportSong({
        format,
        bitDepth: effectiveBitDepth,
        sampleRate,
        startBeats: range.start,
        endBeats: range.end,
        tailSeconds,
        normalize,
        dither: dither && effectiveBitDepth === 16,
      });
      // A dismissed save dialog is not worth a message: no render ever started.
      setResult(r.cancelled && !renderStarted.current ? null : r);
    } catch (err) {
      setResult({ ok: false, cancelled: false, error: String(err), path: "", peakDb: -100, seconds: 0 });
    } finally {
      setRunning(false);
    }
  }

  const clipped = result?.ok && !normalize && effectiveBitDepth !== 32 && result.peakDb > 0.0;

  return (
    <Dialog.Root open={open} onOpenChange={(next) => !running && onOpenChange(next)}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content
          className="panel-dialog__content song-export__content"
          onEscapeKeyDown={(e) => running && e.preventDefault()}
          onPointerDownOutside={(e) => running && e.preventDefault()}
          onInteractOutside={(e) => running && e.preventDefault()}
        >
          <Dialog.Title className="panel-dialog__title">Export Song</Dialog.Title>
          <Dialog.Description className="panel-dialog__description">
            Renders the master output offline, faster than real time. Audio stops while it runs.
          </Dialog.Description>

          <div className="song-export__body">
            <Field label="Range">
              <Chips<RangeMode>
                disabled={running}
                value={effectiveMode}
                onChange={setRangeMode}
                options={[
                  { value: "song", label: "Song", disabled: songEnd <= 0 },
                  { value: "loop", label: "Loop region", disabled: loopRegion === null },
                  { value: "custom", label: "Custom" },
                ]}
              />
            </Field>

            {effectiveMode === "custom" && (
              <Field label="Bars">
                <div className="song-export__bars">
                  <DragNumberInput
                    min={1}
                    value={startBar}
                    disabled={running}
                    onChange={setStartBar}
                    className="field-input song-export__number"
                    aria-label="Start bar"
                  />
                  <span className="song-export__muted">to</span>
                  <DragNumberInput
                    min={2}
                    value={endBar}
                    disabled={running}
                    onChange={setEndBar}
                    className="field-input song-export__number"
                    aria-label="End bar"
                  />
                </div>
              </Field>
            )}

            <p className="song-export__hint">
              {rangeValid
                ? `Bar ${barNumberAt(arrangement, range.start)} to bar ${barNumberAt(arrangement, range.end)}, ${formatDuration(rangeSeconds)} ${
                    tempoMap.constant ? `at ${tempo.toFixed(1)} BPM` : "with tempo changes"
                  }`
                : "The end must come after the start."}
              {songEnd <= 0 && " No song end is set, so only a custom range is available."}
            </p>

            <Field label="Format">
              <Chips<Format>
                disabled={running}
                value={format}
                onChange={setFormat}
                options={[
                  { value: "wav", label: "WAV" },
                  { value: "flac", label: "FLAC" },
                ]}
              />
            </Field>

            <Field label="Bit depth">
              <Chips<BitDepth>
                disabled={running}
                value={effectiveBitDepth}
                onChange={setBitDepth}
                options={[
                  { value: 16, label: "16" },
                  { value: 24, label: "24" },
                  { value: 32, label: "32 float", disabled: format === "flac" },
                ]}
              />
            </Field>

            <Field label="Sample rate">
              <Chips<number>
                disabled={running}
                value={sampleRate}
                onChange={setSampleRate}
                options={[
                  { value: 0, label: deviceRate > 0 ? `Device (${deviceRate})` : "Device" },
                  ...SAMPLE_RATES.map((r) => ({ value: r, label: String(r) })),
                ]}
              />
            </Field>

            <Field label="Tail">
              <div className="song-export__bars">
                <DragNumberInput
                  min={0}
                  max={60}
                  step={0.5}
                  fineStep={0.1}
                  value={tailSeconds}
                  disabled={running}
                  onChange={setTailSeconds}
                  className="field-input song-export__number"
                  aria-label="Tail in seconds"
                />
                <span className="song-export__muted">seconds after the end, for reverb and delay decay</span>
              </div>
            </Field>

            <Field label="Options">
              <div className="song-export__checks">
                <label className="song-export__check">
                  <Checkbox checked={normalize} disabled={running} onChange={(v) => setNormalize(v)} />
                  <span>Normalize peak to -0.3 dB</span>
                </label>
                <label className="song-export__check">
                  <Checkbox checked={dither && effectiveBitDepth === 16} disabled={running || effectiveBitDepth !== 16} onChange={(v) => setDither(v)} />
                  <span>Dither (16-bit only)</span>
                </label>
              </div>
            </Field>

            {running && (
              <div className="song-export__progress">
                <div className="song-export__progress-track">
                  <div className="song-export__progress-fill" style={{ width: `${Math.round(progress * 100)}%` }} />
                </div>
                <span className="song-export__muted">
                  {phase === "encode" ? "Encoding" : "Rendering"} {Math.round(progress * 100)}%
                </span>
              </div>
            )}

            {result && !running && (
              <p
                className={
                  result.ok ? "status-banner status-banner--ok" : "status-banner status-banner--error"
                }
              >
                {result.ok
                  ? `Exported ${formatDuration(result.seconds)} to ${result.path} (peak ${result.peakDb.toFixed(1)} dB)`
                  : result.cancelled
                    ? "Export cancelled."
                    : `Export failed: ${result.error}`}
              </p>
            )}
            {clipped && (
              <p className="status-banner status-banner--warn">
                The mix peaks above 0 dB, so this file clips. Turn on Normalize or lower the master level.
              </p>
            )}
          </div>

          <div className="panel-dialog__footer song-export__footer">
            {running ? (
              <button type="button" className="panel-button" onClick={() => void bridge.cancelSongExport()}>
                Cancel
              </button>
            ) : (
              <>
                <Dialog.Close asChild>
                  <button type="button" className="panel-button">
                    Close
                  </button>
                </Dialog.Close>
                <button
                  type="button"
                  className="panel-button panel-button--primary"
                  disabled={!rangeValid}
                  onClick={() => void startExport()}
                >
                  Export…
                </button>
              </>
            )}
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
