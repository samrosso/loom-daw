// CDP profiler for Loom's WebView2. Launch Loom with
// WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222 first.
// Usage: node profile.mjs <chains> <outDir>
import fs from "node:fs";
import path from "node:path";
import { REACT_HOOK, reactSnapshotExpr } from "./reactHook.mjs";

const CHAINS = Number(process.argv[2] ?? 12);
const OUT = process.argv[3] ?? ".";
// "light" keeps the same node, edge and signal counts but swaps the costly DSP
// (saturation, chorus, reverb) for cheap nodes, so audio CPU stays low and the
// numbers measure the UI rather than a machine starved by the audio thread.
const RECIPE = process.argv[4] ?? "light";
// Optional comma-separated scenario number prefixes to run (e.g. "03,06"); the
// graph is always built and played. Empty runs everything.
const ONLY = (process.argv[5] ?? "").split(",").filter(Boolean);
const wanted = (name) => ONLY.length === 0 || ONLY.some((p) => name.startsWith(p));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function target() {
  for (let i = 0; i < 60; i++) {
    try {
      const list = await (await fetch("http://127.0.0.1:9222/json")).json();
      const page = list.find((t) => t.type === "page");
      if (page) return page.webSocketDebuggerUrl;
    } catch {}
    await sleep(1000);
  }
  throw new Error("no CDP target");
}

// A WebView2 process from a previous run can still answer /json briefly
// after Loom exits, so retry until a socket actually opens.
async function connect() {
  for (let i = 0; i < 30; i++) {
    const sock = new WebSocket(await target());
    const ok = await new Promise((r) => {
      sock.addEventListener("open", () => r(true));
      sock.addEventListener("error", () => r(false));
      setTimeout(() => r(false), 5000);
    });
    if (ok) return sock;
    await sleep(1000);
  }
  throw new Error("could not open CDP socket");
}
const ws = await connect();
let seq = 0;
const pending = new Map();
const events = [];
ws.addEventListener("message", (m) => {
  const msg = JSON.parse(m.data);
  if (msg.id && pending.has(msg.id)) {
    const { res, rej } = pending.get(msg.id);
    pending.delete(msg.id);
    msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
  } else if (msg.method) events.push(msg);
});
// A starved page can stall CDP replies; never wait forever, and fail fast
// with partial results saved if the socket drops.
ws.addEventListener("close", () => {
  for (const { rej } of pending.values()) rej(new Error("CDP socket closed"));
  pending.clear();
});
const send = (method, params = {}) =>
  new Promise((res, rej) => {
    const id = ++seq;
    const timer = setTimeout(() => { pending.delete(id); rej(new Error(`CDP timeout: ${method}`)); }, 90000);
    pending.set(id, { res: (v) => { clearTimeout(timer); res(v); }, rej: (e) => { clearTimeout(timer); rej(e); } });
    ws.send(JSON.stringify({ id, method, params }));
  });
async function evaluate(expr) {
  const r = await send("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails));
  return r.result.value;
}

// Calls a JUCE native function directly, with promise ids far above the app's own.
const NATIVE_HELPER = `
window.__prof ??= (() => {
  let next = 1e9; const waiting = new Map();
  window.__JUCE__.backend.addEventListener("__juce__complete", ({promiseId, result}) => {
    if (waiting.has(promiseId)) { waiting.get(promiseId)(result); waiting.delete(promiseId); }
  });
  return { call: (name, ...params) => new Promise((r) => {
    const id = next++; waiting.set(id, r);
    window.__JUCE__.backend.emitEvent("__juce__invoke", { name, params, resultId: id });
  }) };
})();`;
const call = async (name, ...params) => {
  await evaluate(NATIVE_HELPER);
  return evaluate(`window.__prof.call(${JSON.stringify(name)}, ...${JSON.stringify(params)})`);
};

async function waitForApp() {
  for (let i = 0; i < 60; i++) {
    try {
      if (await evaluate(`!!window.__JUCE__ && document.querySelectorAll('.react-flow__node').length > 0`)) return;
    } catch {}
    await sleep(500);
  }
  throw new Error("app never rendered");
}

const reactSnapshot = () => evaluate(reactSnapshotExpr);

// rAF frame recorder plus long-task observer, reset per scenario.
const RECORDER = `
(() => {
  window.__frames = []; window.__long = [];
  let last = performance.now(); let alive = true; window.__stopRec = () => { alive = false; };
  const loop = (t) => { window.__frames.push(t - last); last = t; if (alive) requestAnimationFrame(loop); };
  requestAnimationFrame(loop);
  try { window.__longObs?.disconnect(); window.__longObs = new PerformanceObserver((l) => l.getEntries().forEach(e => window.__long.push(e.duration))); window.__longObs.observe({type: "longtask", buffered: false}); } catch {}
})();`;

const pct = (a, p) => { const s = [...a].sort((x, y) => x - y); return s[Math.min(s.length - 1, Math.floor(p * s.length))] ?? 0; };
const metricMap = async () => Object.fromEntries((await send("Performance.getMetrics")).metrics.map((m) => [m.name, m.value]));

async function scenario(name, seconds, during) {
  if (!wanted(name)) return { skipped: name };
  await evaluate(RECORDER);
  const r0 = await reactSnapshot();
  const m0 = await metricMap();
  await send("Profiler.start");
  const t0 = Date.now();
  const work = during ? during() : Promise.resolve();
  await sleep(seconds * 1000);
  await work;
  const prof = (await send("Profiler.stop")).profile;
  const m1 = await metricMap();
  const r1 = await reactSnapshot();
  const wall = (Date.now() - t0) / 1000;
  const topComponents = Object.entries(r1.n)
    .map(([k, v]) => [k, v - (r0.n[k] ?? 0)])
    .filter(([, v]) => v > 0)
    .sort((a, b) => b[1] - a[1])
    .slice(0, 15)
    .map(([k, v]) => `${(v / wall).toFixed(1)}/s  ${k}`);
  const frames = await evaluate(`(window.__stopRec(), window.__frames.slice(2))`);
  const longs = await evaluate(`window.__long`);
  const d = (k) => (((m1[k] ?? 0) - (m0[k] ?? 0)) / wall) * 100; // percent of main thread
  fs.writeFileSync(path.join(OUT, `${name}.cpuprofile`), JSON.stringify(prof));
  const res = {
    scenario: name,
    fps: +(frames.length / wall).toFixed(1),
    frameP50ms: +pct(frames, 0.5).toFixed(1),
    frameP95ms: +pct(frames, 0.95).toFixed(1),
    frameMaxMs: +Math.max(0, ...frames).toFixed(1),
    jankFrames_gt33ms: frames.filter((f) => f > 33).length,
    longTasks: longs.length,
    longTaskTotalMs: Math.round(longs.reduce((a, b) => a + b, 0)),
    mainThreadBusyPct: +d("TaskDuration").toFixed(1),
    scriptPct: +d("ScriptDuration").toFixed(1),
    layoutPct: +d("LayoutDuration").toFixed(1),
    styleRecalcPct: +d("RecalcStyleDuration").toFixed(1),
    reactCommitsPerSec: +((r1.c - r0.c) / wall).toFixed(1),
    fibersRenderedPerSec: +((r1.f - r0.f) / wall).toFixed(1),
    topComponents,
    domNodes: await evaluate(`document.getElementsByTagName('*').length`),
    jsHeapMB: +((m1.JSHeapUsedSize ?? 0) / 1048576).toFixed(1),
    topSelfTime: topFunctions(prof, 12),
  };
  console.log(JSON.stringify(res, null, 2));
  return res;
}
function save() {
  fs.writeFileSync(path.join(OUT, "results.json"), JSON.stringify(results, null, 2));
}

function topFunctions(profile, n) {
  const self = new Map();
  const byId = new Map(profile.nodes.map((nd) => [nd.id, nd]));
  const dt = profile.timeDeltas;
  const total = dt.reduce((a, b) => a + b, 0);
  profile.samples.forEach((id, i) => {
    const cf = byId.get(id).callFrame;
    const file = (cf.url || "").split("/").pop();
    const key = `${cf.functionName || "(anon)"} ${file}:${cf.lineNumber + 1}`;
    self.set(key, (self.get(key) ?? 0) + (dt[i] ?? 0));
  });
  return [...self.entries()]
    .sort((a, b) => b[1] - a[1])
    .slice(0, n)
    .map(([k, v]) => `${((v / total) * 100).toFixed(1)}%  ${k}`);
}

async function buildHeavyGraph(chains) {
  const kinds = RECIPE === "heavy"
    ? ["oscillator", "filter", "compressor", "saturation", "chorus", "reverb", "meter"]
    : ["oscillator", "filter", "gain", "pan", "stereoutility", "compressor", "meter"];
  for (let c = 0; c < chains; c++) {
    const ids = [];
    for (let k = 0; k < kinds.length; k++) {
      const r = await call("addNode", kinds[k], 100 + k * 330, 100 + c * 260, 0);
      ids.push(r.newNodeId);
    }
    const lfo = await call("addNode", "lfo", 100 + 330, 100 + c * 260 - 120, 0);
    const lfoId = lfo.newNodeId;
    const state = await call("getGraphState");
    const node = (id) => state.nodes.find((n) => n.id === id);
    const port = (id, dir, kind) => node(id)?.ports.find((p) => p.direction === dir && p.kind === kind);
    for (let k = 0; k + 1 < ids.length; k++) {
      const a = port(ids[k], "out", "audio"), b = port(ids[k + 1], "in", "audio");
      if (a && b) await call("connectEdge", ids[k], a.id, ids[k + 1], b.id);
    }
    // Always On (OscillatorProcessor alwaysOnParamId) makes every chain carry
    // real audio without MIDI. Chains deliberately stop at the Meter and are
    // never wired to Output, so the test makes no sound on the speakers.
    await call("setParam", ids[0], 16, 1);
    // LFO onto the filter's first param-backed control input, if any.
    const lo = port(lfoId, "out", "control"), fi = port(ids[1], "in", "control");
    if (lo && fi) await call("connectEdge", lfoId, lo.id, ids[1], fi.id);
  }
  const s = await call("getGraphState");
  return { nodes: s.nodes.length, edges: s.edges.length };
}

// Synthetic drag across empty-ish canvas space to measure panning.
async function panDrag(seconds) {
  const { w, h } = await evaluate(`({w: innerWidth, h: innerHeight})`);
  const steps = seconds * 60;
  let x = w * 0.5, y = h * 0.9;
  await send("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", clickCount: 1 });
  const deadline = Date.now() + seconds * 1000;
  for (let i = 0; i < steps && Date.now() < deadline; i++) {
    x = w * 0.5 + Math.sin(i / 30) * w * 0.3;
    y = h * 0.9 - Math.abs(Math.cos(i / 40)) * h * 0.4;
    await send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, button: "left", buttons: 1 });
    await sleep(16);
  }
  await send("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", clickCount: 1 });
}

async function wheelZoom(seconds) {
  const { w, h } = await evaluate(`({w: innerWidth, h: innerHeight})`);
  const steps = seconds * 30;
  const deadline = Date.now() + seconds * 1000;
  for (let i = 0; i < steps && Date.now() < deadline; i++) {
    await send("Input.dispatchMouseEvent", { type: "mouseWheel", x: w / 2, y: h / 2, deltaX: 0, deltaY: i % 60 < 30 ? 60 : -60 });
    await sleep(33);
  }
}

await send("Performance.enable");
await send("Profiler.enable");
await send("Profiler.setSamplingInterval", { interval: 1000 });
await send("Runtime.enable");
await send("Page.enable");
await send("Page.addScriptToEvaluateOnNewDocument", { source: REACT_HOOK });
// The hook only exists for documents loaded after it was registered.
await evaluate(`location.reload()`);
await sleep(1500);
await waitForApp();
{
  const injected = await evaluate(`window.__reactStats?.injected ?? 0`);
  if (!injected) throw new Error("React counter hook was never injected: react-dom did not see __REACT_DEVTOOLS_GLOBAL_HOOK__");
  console.log("react counter hook injected:", injected);
}
await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`);

const results = [];
const abort = (e) => { console.log("ABORT:", e.message); results.push({ aborted: e.message }); save(); process.exit(2); };
process.on("uncaughtException", abort);
process.on("unhandledRejection", abort);
save(); results.push(await scenario("01-default-idle", 5));

console.log("building graph...");
const size = await buildHeavyGraph(CHAINS);
console.log("graph", size);
await evaluate(`location.reload()`);
await sleep(1500);
for (let i = 0; i < 60; i++) {
  try { if ((await evaluate(`document.querySelectorAll('.react-flow__node').length`)) >= size.nodes) break; } catch {}
  await sleep(500);
}
await sleep(1500);
// Same framing before every scenario: all nodes fitted on screen.
const fit = async () => { await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`); await sleep(700); };
await fit();
// LOOM_DPR_CAP (env) caps the live overlay's and wire layer's device pixel ratio, for the comparison run.
if (process.env.LOOM_DPR_CAP) {
  await evaluate(`__loomLiveOverlay.setDprCap(${Number(process.env.LOOM_DPR_CAP)}); __loomLiveOverlay.setWireDprCap(${Number(process.env.LOOM_DPR_CAP)})`);
  console.log("dpr cap", process.env.LOOM_DPR_CAP);
}
// LOOM_FIELD_INTERVAL_MS (env) overrides the signal field's still-view frame cap (0 = every frame), and
// LOOM_FIELD_SCALE its resolution scale, for comparison runs.
if (process.env.LOOM_FIELD_INTERVAL_MS || process.env.LOOM_FIELD_SCALE) {
  const opts = {};
  if (process.env.LOOM_FIELD_INTERVAL_MS) opts.minIntervalMs = Number(process.env.LOOM_FIELD_INTERVAL_MS);
  if (process.env.LOOM_FIELD_SCALE) opts.scale = Number(process.env.LOOM_FIELD_SCALE);
  await evaluate(`window.__loomSignalField.tune(${JSON.stringify(opts)})`);
  console.log("field tune", JSON.stringify(opts));
}
results.push({ graph: size });
save(); results.push(await scenario("02-heavy-stopped", 5));
await call("play");
await sleep(1500);
// Proves the graph is actually carrying signal, so runs are comparable.
const signal = await evaluate(`new Promise((r) => {
  let live = 0;
  const tok = window.__JUCE__.backend.addEventListener("tick-batch", (batch) => {
    for (const e of batch) if (e.e === "meter-update") live = Math.max(live, e.p.level.filter((l) => l > 0.001).length);
  });
  setTimeout(() => { window.__JUCE__.backend.removeEventListener(tok); r(live); }, 1500);
})`);
console.log("edges carrying signal:", signal);
results.push({ edgesWithSignal: signal });
const dbg = await call("getDebugStats");
const audio = { recipe: RECIPE, audioCpuLoad: +(dbg.audioCpuLoad ?? 0).toFixed(2), xruns: dbg.xruns, uiTickMs: +(dbg.uiTickMs ?? 0).toFixed(2), bufferSize: dbg.bufferSize, sampleRate: dbg.sampleRate };
console.log("audio:", JSON.stringify(audio));
results.push({ audio });
await fit();
save(); results.push(await scenario("03-heavy-playing", 8));
await fit();
save(); results.push(await scenario("04-heavy-playing-pan", 6, () => panDrag(5)));
await fit();
save(); results.push(await scenario("05-heavy-playing-zoom", 6, () => wheelZoom(5)));
// Same playing graph with the field canvas and the whole React Flow renderer
// hidden: what is left is the cost of the tick handlers plus React work.
//
// display:none alone does NOT stop the signal field's WebGL context: its rAF
// loop keeps issuing the full-screen shader draw into the hidden canvas, which
// keeps the GPU saturated and starves frame production (measured: hiding with
// CSS only gave 16 fps; hiding and making drawArrays a no-op gave 60). So 06
// also makes drawArrays a no-op; 07 is the CSS-only variant kept for
// comparison.
await fit();
const HIDE_CSS = `(() => { const s = document.createElement("style"); s.id = "__perf_hide"; s.textContent = "canvas, .react-flow__renderer { display: none !important; }"; document.head.appendChild(s); })()`;
const UNHIDE_CSS = `document.getElementById("__perf_hide")?.remove()`;
const NO_GL_DRAW = `(() => { const P = WebGL2RenderingContext.prototype; P.__origDraw ??= P.drawArrays; P.drawArrays = function () {}; })()`;
const GL_DRAW = `(() => { const P = WebGL2RenderingContext.prototype; if (P.__origDraw) P.drawArrays = P.__origDraw; })()`;
await evaluate(HIDE_CSS);
await evaluate(NO_GL_DRAW);
await sleep(500);
save(); results.push(await scenario("06-playing-graph-hidden", 8));
await evaluate(GL_DRAW);
await sleep(500);
save(); results.push(await scenario("07-hidden-css-only-gl-drawing", 8));
await evaluate(UNHIDE_CSS);
// Visible graph, but the field's shader draw is a no-op: separates the GPU
// cost of the field from the paint cost of the graph itself.
await fit();
await evaluate(NO_GL_DRAW);
await sleep(500);
save(); results.push(await scenario("08-playing-field-draw-off", 8));
// DOM stillness: mutations inside .react-flow__nodes over 2s of steady playback.
// Wires (.react-flow__edges) and the toolbar are outside that subtree.
if (wanted("08")) {
  const still = await evaluate(`new Promise((r) => {
    const root = document.querySelector('.react-flow__nodes');
    const seen = new Set(); let count = 0; const byTag = {};
    const mo = new MutationObserver((recs) => {
      for (const m of recs) {
        count++; seen.add(m.target);
        const k = (m.target.nodeType === 1 ? (m.target.getAttribute('class') || m.target.tagName) : m.target.parentElement?.getAttribute('class') || '#text').split(' ')[0] + ':' + m.type + (m.attributeName ? ':' + m.attributeName : '');
        byTag[k] = (byTag[k] ?? 0) + 1;
      }
    });
    mo.observe(root, { subtree: true, attributes: true, childList: true, characterData: true });
    setTimeout(() => { mo.disconnect(); r({ mutations: count, elements: seen.size, top: Object.entries(byTag).sort((a, b) => b[1] - a[1]).slice(0, 8) }); }, 2000);
  })`);
  console.log("dom stillness", JSON.stringify(still));
  results.push({ stillness: still });
}
// Same isolation (field draw off, graph visible) while panning and zooming.
await fit();
save(); results.push(await scenario("09-pan-field-off", 6, () => panDrag(5)));
await fit();
save(); results.push(await scenario("10-zoom-field-off", 6, () => wheelZoom(5)));
// Wires hidden: what the SVG wires still cost once the node visuals are static.
await fit();
await evaluate(`(() => { const s = document.createElement("style"); s.id = "__perf_hide_wires"; s.textContent = ".react-flow__edges { display: none !important; }"; document.head.appendChild(s); })()`);
await sleep(500);
save(); results.push(await scenario("11-field-off-wires-hidden", 8));
await evaluate(`document.getElementById("__perf_hide_wires")?.remove()`);
await evaluate(GL_DRAW);
await call("stop");

save();
ws.close();
process.exit(0);









