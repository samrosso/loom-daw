// Asserts almost no React renders while playing. Needs port 9222.
// run-perf.ps1 -Verify runs it after verify-live.mjs.
// Counts fibers via reactHook.mjs. Silent: nothing armed or wired out.
//
// Usage: node verify-renders.mjs
// Exit 0 pass, 1 fail, 2 harness error.
import { setTimeout as sleep } from "node:timers/promises";
import { open, waitForApp } from "./cdp.mjs";
import { REACT_HOOK, reactSnapshotExpr } from "./reactHook.mjs";

// One render per tick means 30+ fibers per second.
// A quiet UI stays well below.
const MAX_FIBERS_PER_SECOND = 30;
const WINDOW_SECONDS = 3;
const VIEWS = ["Level", "Spectrum", "Loudness", "Stereo", "Scope"];

const results = [];
function report(name, pass, detail) {
  results.push({ name, pass });
  console.log(`${pass ? "PASS" : "FAIL"}  ${name}  ${detail}`);
}

async function main() {
  const c = await open();
  await c.send("Page.enable");
  await c.send("Page.addScriptToEvaluateOnNewDocument", { source: REACT_HOOK });
  await c.evaluate("location.reload()");
  await sleep(1500);
  await waitForApp(c);
  if (!(await c.evaluate(`window.__reactStats?.injected ?? 0`))) throw new Error("React counter hook was never injected");

  const kinds = [
    "oscillator", "gain", "bandsplitter", "compressor", "filter", "meter", "recorder", "resampler",
    "sampler", "audioLoop", "sequencer", "pianoroll", "midiRecorder", "midiSwitch", "audioSwitch",
    "envelope", "curveLfo", "lfo",
  ];
  const ids = {};
  for (const [i, kind] of kinds.entries()) {
    ids[kind] = (await c.call("addNode", kind, 100 + (i % 6) * 330, 100 + Math.floor(i / 6) * 320, 0)).newNodeId;
  }
  const state0 = await c.call("getGraphState");
  const mixer = state0.nodes.find((n) => n.kind === "mixer");
  const mixerOut = state0.edges.find((e) => e.fromNode === mixer.id);
  if (mixerOut) await c.call("disconnectEdge", mixerOut.id);

  const state = await c.call("getGraphState");
  const node = (id) => state.nodes.find((n) => n.id === id);
  const port = (id, dir, kind) => node(id)?.ports.find((p) => p.direction === dir && p.kind === kind);
  const wire = async (from, to, kind = "audio") => {
    const a = port(from, "out", kind);
    const b = port(to, "in", kind);
    if (a && b) await c.call("connectEdge", from, a.id, to, b.id);
  };
  await wire(ids.oscillator, ids.gain);
  for (const sink of ["bandsplitter", "compressor", "recorder", "resampler", "audioSwitch"]) await wire(ids.gain, ids[sink]);
  await wire(ids.compressor, ids.meter);
  await wire(ids.gain, mixer.id);
  await wire(ids.sequencer, ids.pianoroll, "midi");
  await wire(ids.sequencer, ids.midiRecorder, "midi");
  await wire(ids.sequencer, ids.midiSwitch, "midi");
  await c.call("setParam", ids.oscillator, 16, 1);

  await c.evaluate("location.reload()");
  await sleep(1500);
  await waitForApp(c);
  await c.evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`);
  await sleep(700);
  await c.call("play");
  await sleep(2000);

  const rate = async () => {
    const a = await c.evaluate(reactSnapshotExpr);
    await sleep(WINDOW_SECONDS * 1000);
    const b = await c.evaluate(reactSnapshotExpr);
    const top = Object.entries(b.n)
      .map(([k, v]) => [k, v - (a.n[k] ?? 0)])
      .filter(([, v]) => v > 0)
      .sort((x, y) => y[1] - x[1])
      .slice(0, 6)
      .map(([k, v]) => `${k} ${(v / WINDOW_SECONDS).toFixed(1)}/s`);
    return { fibers: (b.f - a.f) / WINDOW_SECONDS, commits: (b.c - a.c) / WINDOW_SECONDS, top };
  };

  const kindCount = new Set(state.nodes.map((n) => n.kind)).size;
  const base = await rate();
  report(
    `Playing, ${state.nodes.length} nodes of ${kindCount} kinds`,
    base.fibers < MAX_FIBERS_PER_SECOND,
    `${base.fibers.toFixed(1)} fibers/s, ${base.commits.toFixed(1)} commits/s ${base.top.length ? "(" + base.top.join(", ") + ")" : ""}`
  );

  for (const view of VIEWS) {
    await c.evaluate(`Array.from(document.querySelectorAll('.react-flow__node[data-id="${ids.meter}"] .meter-node__view-tabs button')).find((b) => b.textContent === "${view}")?.click()`);
    await sleep(1000);
    const r = await rate();
    report(
      `Playing, Meter view ${view}`,
      r.fibers < MAX_FIBERS_PER_SECOND,
      `${r.fibers.toFixed(1)} fibers/s, ${r.commits.toFixed(1)} commits/s ${r.top.length ? "(" + r.top.join(", ") + ")" : ""}`
    );
  }
  await c.call("stop");

  // Control: toggling Overview must render, proving the counter works.
  const before = await c.evaluate(reactSnapshotExpr);
  await c.evaluate(`document.querySelector('button[aria-label="Overview"]')?.click()`);
  await sleep(500);
  await c.evaluate(`document.querySelector('button[aria-label="Overview"]')?.click()`);
  await sleep(500);
  const after = await c.evaluate(reactSnapshotExpr);
  report("Control: counter sees a real render", after.f - before.f > 0, `${after.f - before.f} fibers rendered by toggling the Overview panel`);
  c.ws.close();
}

try {
  await main();
} catch (e) {
  console.log("HARNESS ERROR:", e.message);
  process.exit(2);
}
const failed = results.filter((r) => !r.pass).length;
console.log(failed === 0 ? "RENDER CHECK PASS" : `RENDER CHECK FAIL (${failed} of ${results.length})`);
process.exit(failed === 0 ? 0 : 1);
