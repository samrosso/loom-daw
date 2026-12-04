/**
 * The canvas debug-info readout, pinned just above the minimap. Toggled by
 * Settings > General's "Debug info" (persisted in AppSettings, so it comes
 * back on relaunch).
 *
 * Two halves, deliberately measured on different sides of the bridge:
 *
 *  - the frontend half (frame rate, frame time, JS heap, what React Flow is
 *    actually rendering right now) can only be seen from in here — the
 *    WebView paints on its own compositor clock that the C++ message thread
 *    never observes;
 *  - the native half (audio device, CPU load, xruns, latencies, the real
 *    graph's node/edge counts, and the 30Hz push loop's own tick cost) comes
 *    from one `getDebugStats` pull — see SettingsBridge::handleGetDebugStats
 *    for why it's a pull and not another push event.
 *
 * The whole thing only mounts while the setting is on, so nothing here polls,
 * animates, or costs anything when it's off. While on, everything refreshes
 * together a couple of times a second, which is as fast as a human reads it
 * and slow enough that the overlay doesn't distort the numbers it's
 * reporting. Frame timing is a short rAF burst per window, not a loop that
 * runs all the time, and the whole panel commits once per window.
 */
import { useEffect, useState } from "react";
import { Panel, useStoreApi } from "@xyflow/react";
import { useGraphStore } from "@/store";
import * as bridge from "@/bridge";
import type { DebugStats } from "@/types";

// How often the native pull, the frame-rate burst and the panel refresh.
const REFRESH_MS = 500;

// Chrome-only, and only exposed on some builds — hence the hand-rolled shape
// rather than a lib.dom type. Absent means the heap row is simply skipped.
interface PerformanceMemory {
  usedJSHeapSize: number;
  jsHeapSizeLimit: number;
}

function readHeap(): PerformanceMemory | null {
  const memory = (performance as Performance & { memory?: PerformanceMemory }).memory;
  return memory ?? null;
}

interface CanvasCounts {
  renderedNodes: number;
  renderedEdges: number;
  selectedNodes: number;
  zoom: number;
}

function formatMs(value: number, digits = 1): string {
  return `${value.toFixed(digits)} ms`;
}

function samplesToMs(samples: number, sampleRate: number): string {
  if (sampleRate <= 0) return "—";
  return formatMs((samples / sampleRate) * 1000.0, 1);
}

function formatMb(bytes: number): string {
  return `${(bytes / (1024 * 1024)).toFixed(0)} MB`;
}

function Row({ label, value, warn }: { label: string; value: string; warn?: boolean }) {
  return (
    <div className="debug-overlay__row">
      <span className="debug-overlay__label">{label}</span>
      <span className={warn ? "debug-overlay__value debug-overlay__value--warn" : "debug-overlay__value"}>{value}</span>
    </div>
  );
}

function Section({ title, children }: { title: string; children: React.ReactNode }) {
  return (
    <div className="debug-overlay__section">
      <div className="debug-overlay__section-title">{title}</div>
      {children}
    </div>
  );
}

// Everything the panel shows, committed together once per refresh window so
// the panel renders twice a second, not once per animation frame or per push.
interface DebugSnapshot {
  fps: number;
  worstFrameMs: number;
  stats: DebugStats | null;
  counts: CanvasCounts;
  heap: PerformanceMemory | null;
}

const INITIAL_SNAPSHOT: DebugSnapshot = {
  fps: 0,
  worstFrameMs: 0,
  stats: null,
  counts: { renderedNodes: 0, renderedEdges: 0, selectedNodes: 0, zoom: 1 },
  heap: null,
};

// rAF callbacks sampled per refresh window. Enough for a stable average and a
// worst-frame reading; the rest of the window runs no animation-frame work.
const BURST_FRAMES = 8;

function DebugOverlayPanel() {
  const storeApi = useStoreApi();

  const [snapshot, setSnapshot] = useState<DebugSnapshot>(INITIAL_SNAPSHOT);
  // Drops to the corner itself when the minimap is hidden.
  const minimapVisible = useGraphStore((s) => s.minimapVisible);

  useEffect(() => {
    let cancelled = false;
    let inFlight = false;
    let handle = 0;

    // Frame timing in a short rAF burst per refresh window instead of a loop
    // that runs for the panel's whole lifetime. Frame rate is computed from
    // the burst alone; the counters live in this closure, not in React state,
    // so nothing re-renders per frame.
    const sampleBurst = () =>
      new Promise<{ fps: number; worstFrameMs: number }>((resolve) => {
        let first = 0;
        let last = 0;
        let worst = 0;
        let count = 0;
        const onFrame = (now: number) => {
          if (count > 0) {
            const delta = now - last;
            if (delta > worst) worst = delta;
          } else {
            first = now;
          }
          last = now;
          count += 1;
          if (count >= BURST_FRAMES) {
            resolve({ fps: last > first ? ((count - 1) * 1000) / (last - first) : 0, worstFrameMs: worst });
            return;
          }
          handle = requestAnimationFrame(onFrame);
        };
        handle = requestAnimationFrame(onFrame);
      });

    const refresh = async () => {
      // A hidden window pauses rAF, so a burst can outlast the interval; never
      // stack a second one on top.
      if (inFlight) return;
      inFlight = true;

      // Read once, off the subscription — subscribing to React Flow's node
      // store would re-render this panel on every drag frame, which is
      // exactly the load the frame counter is trying to measure.
      const state = storeApi.getState();
      const counts: CanvasCounts = {
        renderedNodes: state.nodes.length,
        renderedEdges: state.edges.length,
        selectedNodes: state.nodes.filter((n) => n.selected).length,
        zoom: state.transform[2],
      };
      const heap = readHeap();

      try {
        const [frame, stats] = await Promise.all([sampleBurst(), bridge.getDebugStats()]);
        if (!cancelled) setSnapshot({ fps: frame.fps, worstFrameMs: frame.worstFrameMs, stats, counts, heap });
      } finally {
        inFlight = false;
      }
    };

    void refresh();
    const timer = window.setInterval(() => void refresh(), REFRESH_MS);
    return () => {
      cancelled = true;
      cancelAnimationFrame(handle);
      window.clearInterval(timer);
    };
  }, [storeApi]);

  const { fps, worstFrameMs, stats, counts, heap } = snapshot;
  const sampleRate = stats?.sampleRate ?? 0;
  const roundTripSamples = stats != null ? stats.outputLatencySamples + stats.graphLatencySamples : 0;

  return (
    <Panel
      position="bottom-right"
      className={minimapVisible ? "debug-overlay" : "debug-overlay debug-overlay--no-minimap"}
    >
      <Section title="Frame">
        <Row label="FPS" value={fps.toFixed(0)} warn={fps > 0 && fps < 30} />
        <Row label="Worst frame" value={formatMs(worstFrameMs, 0)} warn={worstFrameMs > 100} />
        {heap != null && <Row label="JS heap" value={`${formatMb(heap.usedJSHeapSize)} / ${formatMb(heap.jsHeapSizeLimit)}`} />}
      </Section>

      <Section title="Canvas">
        <Row
          label="Nodes"
          value={stats != null ? `${counts.renderedNodes} shown / ${stats.nodeCount}` : String(counts.renderedNodes)}
        />
        <Row
          label="Edges"
          value={stats != null ? `${counts.renderedEdges} shown / ${stats.edgeCount}` : String(counts.renderedEdges)}
        />
        <Row label="Selected" value={String(counts.selectedNodes)} />
        <Row label="Zoom" value={`${(counts.zoom * 100).toFixed(0)}%`} />
        {stats != null && stats.pluginNodeCount > 0 && <Row label="Plugins" value={String(stats.pluginNodeCount)} />}
      </Section>

      <Section title="UI thread">
        {/* The 30Hz push loop's own cost. gap is what the message thread
            actually delivered between the last two ticks — ~33ms when
            healthy, higher whenever something else blocked it. */}
        <Row label="Tick" value={formatMs(stats?.uiTickMs ?? 0, 2)} warn={(stats?.uiTickMs ?? 0) > 8} />
        <Row label="Tick gap" value={formatMs(stats?.uiTickGapMs ?? 0, 0)} warn={(stats?.uiTickGapMs ?? 0) > 66} />
        <Row
          label="Slowest"
          value={stats?.uiTickSlowestSection ? `${stats.uiTickSlowestSection} ${formatMs(stats.uiTickSlowestMs, 2)}` : "—"}
        />
      </Section>

      <Section title="Audio">
        <Row label="Device" value={stats?.audioDeviceOpen ? (stats.audioDeviceName || "open") : "closed"} warn={stats != null && !stats.audioDeviceOpen} />
        <Row label="Rate" value={sampleRate > 0 ? `${(sampleRate / 1000).toFixed(1)} kHz` : "—"} />
        <Row label="Buffer" value={stats != null ? `${stats.bufferSize} sm / ${samplesToMs(stats.bufferSize, sampleRate)}` : "—"} />
        <Row
          label="CPU"
          value={stats != null ? `${(stats.audioCpuLoad * 100).toFixed(1)}%` : "—"}
          warn={(stats?.audioCpuLoad ?? 0) > 0.7}
        />
        <Row label="Dropouts" value={String(stats?.xruns ?? 0)} warn={(stats?.xruns ?? 0) > 0} />
        <Row
          label="Worst callback"
          value={stats != null ? `${((stats.worstCallbackLoad ?? 0) * 100).toFixed(0)}%` : "—"}
          warn={(stats?.worstCallbackLoad ?? 0) > 0.8}
        />
        <Row label="Overruns" value={String(stats?.callbackOverruns ?? 0)} warn={(stats?.callbackOverruns ?? 0) > 0} />
        <Row label="Mod block" value={stats == null ? "—" : stats.modulationBlockSize > 0 ? `${stats.modulationBlockSize} sm` : "off"} />
      </Section>

      <Section title="Render">
        <Row
          label="Threads"
          value={stats == null ? "—" : stats.renderEngine === "juce" ? "JUCE (legacy)" : String(stats.renderThreads)}
          warn={stats?.renderEngine === "juce"}
        />
        <Row
          label="Busy"
          value={stats == null ? "—" : stats.renderThreadBusy.map((b) => `${Math.round(b * 100)}`).join(" ") + " %"}
        />
        <Row
          label="Efficiency"
          value={stats == null || stats.renderParallelEfficiency < 0 ? "—" : `${Math.round(stats.renderParallelEfficiency * 100)}%`}
        />
        <Row
          label="Passes"
          value={stats == null ? "—" : `${stats.renderParallelPasses} par / ${stats.renderSerialPasses} ser`}
        />
        <Row
          label="Pass work"
          value={stats == null ? "—" : `${stats.renderPassWorkUs.toFixed(0)} us x${stats.renderParallelism.toFixed(1)}`}
        />
      </Section>

      <Section title="Latency">
        <Row label="Output" value={stats != null ? samplesToMs(stats.outputLatencySamples, sampleRate) : "—"} />
        <Row label="Input" value={stats != null ? samplesToMs(stats.inputLatencySamples, sampleRate) : "—"} />
        {/* Plugin-latency compensation's rolled-up total — see
            SettingsBridge::handleGetAudioDeviceSettings' comment on it. */}
        <Row label="Graph" value={stats != null ? `${stats.graphLatencySamples} sm / ${samplesToMs(stats.graphLatencySamples, sampleRate)}` : "—"} />
        <Row label="Out + graph" value={stats != null ? samplesToMs(roundTripSamples, sampleRate) : "—"} />
      </Section>
    </Panel>
  );
}

export function DebugOverlay() {
  const enabled = useGraphStore((s) => s.generalSettings?.debugInfoEnabled ?? false);
  // Gate by mounting, not by an early return inside the panel: off must mean
  // no rAF loop and no polling at all, not a hidden component still running.
  return enabled ? <DebugOverlayPanel /> : null;
}
