/**
 * Subgraph freeze dialog. Picks the loop to render (a start bar and a
 * length in bars), then hands it to ProjectBridge::handleFreezeNode, which
 * renders the node and everything upstream that feeds only it offline and
 * swaps the set for the loop. Like Export Song, the dialog cannot be
 * dismissed while the render runs: it shows progress and the only way out
 * is Cancel.
 *
 * openFreezeDialog(nodeId) opens it from anywhere (the canvas context
 * menu). <FreezeDialogHost /> is mounted once, in App.tsx. Same Radix
 * Dialog shell and green "selected" chips as ExportSong.tsx.
 */
import { useEffect, useState } from "react";
import { create } from "zustand";
import * as Dialog from "@radix-ui/react-dialog";
import * as bridge from "@/bridge";
import type { FreezeResult } from "@/bridge";
import { useGraphStore } from "@/store";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";
import { beatOfBar, buildTempoMap, tempoPointsInEffect } from "@/arrangement/arrangementMath";

const BAR_CHOICES = [1, 2, 4, 8, 16, 32];
const MAX_BARS = 256;   // ProjectController::maxFreezeBars

// Several targets come from a multi-selection (freezeTargets in
// lib/freezeLock.ts). They freeze one after another with the same loop,
// each its own undo step, and the run stops at the first failure.
const useFreezeDialog = create<{ nodeIds: number[] }>(() => ({ nodeIds: [] }));

export function openFreezeDialog(nodeIds: number | number[]) {
  useFreezeDialog.setState({ nodeIds: Array.isArray(nodeIds) ? nodeIds : [nodeIds] });
}

function formatDuration(seconds: number): string {
  if (!Number.isFinite(seconds) || seconds <= 0) return "0:00";
  const whole = Math.round(seconds);
  return `${Math.floor(whole / 60)}:${(whole % 60).toString().padStart(2, "0")}`;
}

export function FreezeDialogHost() {
  const nodeIds = useFreezeDialog((s) => s.nodeIds);
  const nodes = useGraphStore((s) => s.nodes);
  const arrangement = useGraphStore((s) => s.arrangement);
  const tempo = useGraphStore((s) => s.tempo);
  const liveMode = useGraphStore((s) => s.arrangementLiveMode);
  const fetchArrangement = useGraphStore((s) => s.fetchArrangement);
  const refresh = useGraphStore((s) => s.refresh);

  const [startBar, setStartBar] = useState(1);
  const [bars, setBars] = useState(4);
  const [running, setRunning] = useState(false);
  const [progress, setProgress] = useState(0);
  const [result, setResult] = useState<FreezeResult | null>(null);
  const [current, setCurrent] = useState(0);

  const open = nodeIds.length > 0;

  useEffect(() => {
    if (!open) return;
    setResult(null);
    setProgress(0);
    setCurrent(0);
    void fetchArrangement();
  }, [open, fetchArrangement]);

  useEffect(
    () =>
      bridge.onFreezeProgress((e) => {
        if (e.active) setProgress(e.progress);
      }),
    []
  );

  const close = () => useFreezeDialog.setState({ nodeIds: [] });

  const startBeat = beatOfBar(arrangement, startBar - 1);
  const endBeat = beatOfBar(arrangement, startBar - 1 + bars);
  const tempoMap = buildTempoMap(tempo, tempoPointsInEffect(arrangement, liveMode));
  const seconds = tempoMap.secondsAt(endBeat) - tempoMap.secondsAt(startBeat);
  const labelOf = (id: number) => {
    const node = nodes.find((n) => Number(n.id) === id);
    return node?.data.name || node?.data.pluginName || "this node";
  };
  const many = nodeIds.length > 1;

  async function startFreeze() {
    if (nodeIds.length === 0) return;
    setResult(null);
    setProgress(0);
    setRunning(true);
    let done = 0;
    try {
      for (const [i, id] of nodeIds.entries()) {
        setCurrent(i);
        setProgress(0);
        const r = await bridge.freezeNode(id, startBar, bars);
        if (!r.ok) {
          setResult(many && !r.cancelled ? { ...r, error: `${labelOf(id)}: ${r.error}` } : r);
          return;
        }
        done++;
      }
      await refresh();
      close();
    } catch (err) {
      setResult({ ok: false, cancelled: false, error: String(err) });
    } finally {
      setRunning(false);
      // Freezes that landed before a failure stay; show them.
      if (done > 0 && done < nodeIds.length) {
        void refresh();
        useFreezeDialog.setState({ nodeIds: nodeIds.slice(done) });
      }
    }
  }

  return (
    <Dialog.Root open={open} onOpenChange={(next) => !next && !running && close()}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content
          className="panel-dialog__content song-export__content"
          onEscapeKeyDown={(e) => running && e.preventDefault()}
          onPointerDownOutside={(e) => running && e.preventDefault()}
          onInteractOutside={(e) => running && e.preventDefault()}
        >
          <Dialog.Title className="panel-dialog__title">Freeze</Dialog.Title>
          <Dialog.Description className="panel-dialog__description">
            {many
              ? `Renders each of ${nodeIds.map(labelOf).join(", ")} and everything that feeds only it into its own loop, then plays the loops instead.`
              : `Renders ${labelOf(nodeIds[0])} and everything that feeds only it into a loop, then plays the loop instead.`}{" "}
            Frozen nodes use no CPU and are locked until you unfreeze. Audio stops while it renders.
          </Dialog.Description>

          <div className="song-export__body">
            <div className="song-export__field">
              <span className="song-export__label">Start bar</span>
              <div className="song-export__control">
                <DragNumberInput
                  min={1}
                  value={startBar}
                  disabled={running}
                  onChange={setStartBar}
                  className="field-input song-export__number"
                  aria-label="Start bar"
                />
              </div>
            </div>

            <div className="song-export__field">
              <span className="song-export__label">Length</span>
              <div className="song-export__control">
                <div className="song-export__chips">
                  {BAR_CHOICES.map((choice) => (
                    <button
                      key={choice}
                      type="button"
                      disabled={running}
                      className={chipButtonClass(choice === bars ? "selected" : "neutral", "song-export__chip")}
                      onClick={() => setBars(choice)}
                    >
                      {choice}
                    </button>
                  ))}
                  <DragNumberInput
                    min={1}
                    max={MAX_BARS}
                    value={bars}
                    disabled={running}
                    onChange={setBars}
                    className="field-input song-export__number"
                    aria-label="Length in bars"
                  />
                </div>
              </div>
            </div>

            <p className="song-export__hint">
              Bars {startBar} to {startBar + bars - 1}, {formatDuration(seconds)}
              {tempoMap.constant ? ` at ${tempo.toFixed(1)} BPM` : " with tempo changes"}. The loop keeps this
              phase: bar {startBar} of the song plays its start. What rings past the end wraps into the start.
            </p>

            {running && (
              <div className="song-export__progress">
                <div className="song-export__progress-track">
                  <div
                    className="song-export__progress-fill"
                    style={{ width: `${Math.round(((current + progress) / nodeIds.length) * 100)}%` }}
                  />
                </div>
                <span className="song-export__muted">
                  {many ? `Rendering ${labelOf(nodeIds[current])}, ${current + 1} of ${nodeIds.length}: ` : "Rendering "}
                  {Math.round(progress * 100)}%
                </span>
              </div>
            )}

            {result && !running && (
              <p className="status-banner status-banner--error">
                {result.cancelled ? "Freeze cancelled." : `Freeze failed: ${result.error}`}
              </p>
            )}
          </div>

          <div className="panel-dialog__footer song-export__footer">
            {running ? (
              <button type="button" className="panel-button" onClick={() => void bridge.cancelFreeze()}>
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
                  onClick={() => void startFreeze()}
                >
                  Freeze
                </button>
              </>
            )}
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
