// Pointer-to-canvas latency harness for Loom's WebView2 (pan or node drag).
// Launch Loom with WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222
// first (run-perf.ps1 -Drag does that and enforces the wall-clock budget).
//
// Usage: node drag-latency.mjs <pan|node> <playing 0|1> <outDir> [chains=12] [doneFile]
//
// Env: LOOM_DRAG_SECONDS (gesture length, default 2), LOOM_PROFILE=1 (add a CPU profile,
// opt-in: it costs ~0.8s of the 10s run budget and perturbs timing), LOOM_NO_TRACE=1
// (skip the CDP trace), LOOM_REACT=1 (React commit/fiber counters, one extra reload),
// LOOM_DRAG_CADENCE_MS (input spacing, default 8), and the A/B toggles applied
// before the gesture: LOOM_NO_FIELD (WebGL drawArrays no-op), LOOM_NO_WIRES_CANVAS
// (.live-wires), LOOM_NO_OVERLAY (.live-overlay), LOOM_NO_BG (.react-flow__background),
// LOOM_NO_MINIMAP (.react-flow__minimap), LOOM_NO_EDGES (.react-flow__edges).
//
// doneFile is written the moment the last CDP call is finished, so the caller can
// kill Loom then; trace parsing, source-map lookups and printing happen afterwards.
import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import { open } from "./cdp.mjs";
import { REACT_HOOK, reactSnapshotExpr } from "./reactHook.mjs";

const SCENARIO = process.argv[2] === "pan" ? "pan" : "node";
const PLAYING = process.argv[3] === "1";
const OUT = process.argv[4] ?? ".";
const CHAINS = Number(process.argv[5] ?? 12);
const DONE_FILE = process.argv[6] ?? "";
const SECONDS = Number(process.env.LOOM_DRAG_SECONDS ?? 2);
const CADENCE = Number(process.env.LOOM_DRAG_CADENCE_MS ?? 8);
const DO_PROFILE = process.env.LOOM_PROFILE === "1"; // 1ms-interval profile costs ~0.8s of the 10s budget, so it is opt-in
const REACT_ON = process.env.LOOM_REACT === "1";
const DO_TRACE = !process.env.LOOM_NO_TRACE;
const TOGGLES = Object.keys(process.env).filter((k) => /^LOOM_NO_(FIELD|WIRES_CANVAS|OVERLAY|BG|MINIMAP|EDGES)$/.test(k) && process.env[k] === "1");
const T0 = Date.now();
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const stages = [];
const stage = (n) => { stages.push(`${n} ${Date.now() - T0}ms`); fs.appendFileSync(path.join(OUT, "drag-stages.log"), `${n} ${Date.now() - T0}ms\n`); };
try { fs.unlinkSync(path.join(OUT, "drag-stages.log")); } catch {}

const pct = (a, p) => { if (!a.length) return NaN; const s = [...a].sort((x, y) => x - y); return s[Math.min(s.length - 1, Math.floor(p * s.length))]; };
const f1 = (v) => (Number.isFinite(v) ? v.toFixed(1) : "-");
const row = (a) => ({ n: a.length, p50: pct(a, 0.5), p95: pct(a, 0.95), max: a.length ? Math.max(...a) : NaN });

stage("node-start");
const c = await open();
const { ws, send, evaluate } = c;
const traceEvents = [];
let traceDone;
ws.addEventListener("message", (m) => {
  const msg = JSON.parse(m.data);
  if (msg.method === "Tracing.dataCollected") traceEvents.push(...msg.params.value);
  else if (msg.method === "Tracing.tracingComplete") traceDone?.();
});
stage("cdp-open");
for (let i = 0; i < 100; i++) {
  try { if (await evaluate(`!!window.__JUCE__?.backend && !!document.querySelector('.react-flow__pane')`)) break; } catch {}
  await sleep(50);
}
stage("app-ready");

await send("Performance.enable");
await send("Profiler.enable");
await send("Page.enable");
await send("Page.addScriptToEvaluateOnNewDocument", { source: REACT_HOOK });

// ---- graph build, all inside the page (one CDP round trip) -------------------
const KINDS = ["oscillator", "filter", "gain", "pan", "stereoutility", "compressor", "meter"];
const BUILD = `(async () => {
  let nextId = 3e9; const waiting = new Map();
  window.__JUCE__.backend.addEventListener("__juce__complete", ({promiseId, result}) => {
    const w = waiting.get(promiseId); if (w) { waiting.delete(promiseId); w(result); }
  });
  const call = (name, ...params) => new Promise((r) => {
    const id = nextId++; waiting.set(id, r);
    window.__JUCE__.backend.emitEvent("__juce__invoke", { name, params, resultId: id });
  });
  const kinds = ${JSON.stringify(KINDS)}; const chains = ${CHAINS};
  const jobs = [];
  for (let ch = 0; ch < chains; ch++) {
    for (let k = 0; k < kinds.length; k++) jobs.push(call("addNode", kinds[k], 100 + k * 330, 100 + ch * 260, 0));
    jobs.push(call("addNode", "lfo", 100 + 330, 100 + ch * 260 - 120, 0));
  }
  const added = await Promise.all(jobs);
  const state = await call("getGraphState");
  const node = (id) => state.nodes.find((n) => n.id === id);
  const port = (id, dir, kind) => node(id)?.ports.find((p) => p.direction === dir && p.kind === kind);
  const per = kinds.length + 1; const edgeJobs = [];
  for (let ch = 0; ch < chains; ch++) {
    const ids = added.slice(ch * per, ch * per + kinds.length).map((r) => r.newNodeId);
    const lfoId = added[ch * per + kinds.length].newNodeId;
    for (let k = 0; k + 1 < ids.length; k++) {
      const a = port(ids[k], "out", "audio"), b = port(ids[k + 1], "in", "audio");
      if (a && b) edgeJobs.push(call("connectEdge", ids[k], a.id, ids[k + 1], b.id));
    }
    edgeJobs.push(call("setParam", ids[0], 16, 1));
    const lo = port(lfoId, "out", "control"), fi = port(ids[1], "in", "control");
    if (lo && fi) edgeJobs.push(call("connectEdge", lfoId, lo.id, ids[1], fi.id));
  }
  await Promise.all(edgeJobs);
  const s = await call("getGraphState");
  return { nodes: s.nodes.length, edges: s.edges.length, ids: s.nodes.map((n) => String(n.id)) };
})()`;
// The store only learns about backend changes it made itself, so a graph built through
// raw native calls needs a refetch. Reloading costs 1.5s+ of the 10s budget, so the store's
// own refresh() is called instead (see REFRESH below). LOOM_REACT=1 reloads once, on the
// still-empty app, before the build, so the React render-count hook is in place; that
// costs about 0.7s more.
const domCounts = () => evaluate(`[document.querySelectorAll('.react-flow__node').length, document.querySelectorAll('.react-flow__edge').length]`);
const key = (k) => evaluate(`window.dispatchEvent(new KeyboardEvent("keydown", { key: ${JSON.stringify(k)}, ctrlKey: true, bubbles: true }))`);
if (process.env.LOOM_REACT === "1") {
  await evaluate(`location.reload()`);
  await sleep(250);
  for (let i = 0; i < 200; i++) {
    try { if (await evaluate(`!!window.__JUCE__?.backend && !!document.querySelector('.react-flow__pane')`)) break; } catch {}
    await sleep(50);
  }
  stage("reloaded-empty");
}
const base = (await domCounts())[0];
const size = await evaluate(BUILD);
stage("graph-built");
// App.tsx subscribes to the store's `refresh` action, so a React hook slot on the App fiber
// holds that very function. Finding it there and calling it is the app's own full refetch,
// without a reload.
const REFRESH = `(async () => {
  const root = document.getElementById("root") || document.body.firstElementChild;
  const k = Object.keys(root).find((k) => k.startsWith("__reactContainer$"));
  const stack = [root[k]]; let fn = null;
  while (stack.length && !fn) {
    const x = stack.pop();
    if (x.tag === 0) for (let h = x.memoizedState, i = 0; h && typeof h === "object" && i < 60; h = h.next, i++) {
      const s = h.memoizedState;
      if (typeof s === "function" && String(s).includes("getGraphState")) { fn = s; break; }
    }
    if (x.sibling) stack.push(x.sibling);
    if (x.child) stack.push(x.child);
  }
  if (!fn) return false;
  await fn();
  return true;
})()`;
const refreshed = await evaluate(REFRESH);
let counts = await domCounts();
for (let i = 0; i < 40 && counts[0] < size.nodes; i++) { await sleep(25); counts = await domCounts(); }
if (counts[0] < size.nodes) {
  stage(`store refresh ${refreshed ? "ran but dom" : "not found, dom"} ${JSON.stringify(counts)}, reloading`);
  await evaluate(`location.reload()`);
  await sleep(300);
  counts = await domCounts().catch(() => [0, 0]);
  for (let i = 0; i < 160 && counts[0] < size.nodes; i++) { await sleep(25); counts = await domCounts().catch(() => counts); }
}
for (let i = 0; i < 40 && counts[1] < size.edges; i++) { await sleep(25); counts = await domCounts().catch(() => counts); }
const domSynced = counts[0] >= size.nodes && counts[1] >= size.edges;
size.domNodes = counts[0]; size.domEdges = counts[1];
stage(`dom-synced(${counts[0]}/${size.nodes} nodes, ${counts[1]}/${size.edges} edges)`);
const injected = await evaluate(`window.__reactStats?.injected ?? 0`);
const fit = async () => {
  await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`);
  let last = "";
  for (let i = 0; i < 30; i++) {
    await sleep(60);
    const t = await evaluate(`document.querySelector('.react-flow__viewport')?.style.transform ?? ""`);
    if (t && t === last) return;
    last = t;
  }
};
await fit();
stage("fit");
if (PLAYING) {
  const pr = await Promise.race([c.call("play"), sleep(3000).then(() => "timeout")]);
  stage(`play-called (${pr === "timeout" ? "no reply" : "isPlaying=" + pr?.isPlaying})`);
  await sleep(250);
  stage("playing");
}

// ---- toggles ------------------------------------------------------------------
const CSS_TOGGLES = {
  LOOM_NO_WIRES_CANVAS: ".live-wires",
  LOOM_NO_OVERLAY: ".live-overlay",
  LOOM_NO_BG: ".react-flow__background",
  LOOM_NO_MINIMAP: ".react-flow__minimap",
  LOOM_NO_EDGES: ".react-flow__edges",
};
const hideCss = TOGGLES.filter((t) => CSS_TOGGLES[t]).map((t) => `${CSS_TOGGLES[t]} { display: none !important; }`).concat(process.env.LOOM_EXTRA_CSS ?? []).join("\n");
if (hideCss) await evaluate(`(() => { const s = document.createElement("style"); s.textContent = ${JSON.stringify(hideCss)}; document.head.appendChild(s); })()`);
if (TOGGLES.includes("LOOM_NO_FIELD")) await evaluate(`(() => { const P = WebGL2RenderingContext.prototype; P.__origDraw ??= P.drawArrays; P.drawArrays = function () {}; })()`);
if (TOGGLES.length || hideCss) await sleep(150);

// ---- pick the gesture start point and verify it hits the right element ----------
const PICK = `(() => {
  const mode = ${JSON.stringify(SCENARIO)};
  const known = new Set(${JSON.stringify(size.ids)});
  const w = innerWidth, h = innerHeight;
  if (mode === "pan") {
    const cand = [];
    for (let y = 0.2; y <= 0.9; y += 0.05) for (let x = 0.2; x <= 0.9; x += 0.05) cand.push([w * x, h * y]);
    cand.sort((a, b) => Math.hypot(a[0] - w / 2, a[1] - h / 2) - Math.hypot(b[0] - w / 2, b[1] - h / 2));
    for (const [x, y] of cand) {
      const el = document.elementFromPoint(x, y);
      if (el && el.classList.contains("react-flow__pane")) return { x: Math.round(x), y: Math.round(y), w, h };
    }
    return { err: "no empty pane point found", w, h };
  }
  const best = [];
  for (const n of document.querySelectorAll(".react-flow__node")) {
    if (!known.has(n.getAttribute("data-id"))) continue;
    const hd =n.querySelector(".node-box__header") || n.querySelector("[class*=header]");
    if (!hd) continue;
    const r = hd.getBoundingClientRect();
    if (r.width < 8 || r.height < 3) continue;
    const x = Math.round(r.left + Math.min(r.width * 0.25, 18)), y = Math.round(r.top + r.height / 2);
    if (x < 40 || y < 40 || x > w - 40 || y > h - 40) continue;
    const el = document.elementFromPoint(x, y);
    if (!el || !n.contains(el) || el.closest("button, input, select, textarea, .nodrag, .react-flow__handle")) continue;
    best.push({ x, y, id: n.getAttribute("data-id"), d: Math.hypot(x - w / 2, y - h / 2), hh: r.height });
  }
  best.sort((a, b) => a.d - b.d);
  return best[0] ? { ...best[0], w, h } : { err: "no draggable header found", w, h };
})()`;
const pick = await evaluate(PICK);
if (pick.err) throw new Error(pick.err);

// ---- in-page recorder -----------------------------------------------------------
function recorderMain(mode, nodeId) {
  const T = /translate(?:3d)?\(\s*(-?[\d.]+(?:e[+-]?\d+)?)px,\s*(-?[\d.]+(?:e[+-]?\d+)?)px/;
  const S = /scale\(\s*(-?[\d.]+)/;
  const vp = document.querySelector(".react-flow__viewport");
  let nodeEl = null;
  if (mode === "node") for (const n of document.querySelectorAll(".react-flow__node")) if (n.getAttribute("data-id") === nodeId) nodeEl = n;
  // getBoundingClientRect is the ground truth for where the DOM is on screen (zoom and
  // viewport included); it forces a layout if one is pending, which the frame needs anyway.
  void T; void S;
  const readDom = () => {
    const r = (mode === "pan" ? vp : nodeEl).getBoundingClientRect();
    return [r.left, r.top];
  };
  const R = { ev: [], pev: [], frames: [], q: [], down: null, done: false };
  // d3-drag / d3-zoom stop the event at window capture (stopImmediatePropagation), so a
  // bubble-phase listener never runs and cannot bracket the handlers. Instead a
  // MessageChannel message posted from the capture listener reports when the next task
  // starts: capture-to-next-task = every synchronous handler plus anything queued ahead.
  // The exact per-handler time (EventDispatch durations) comes from the trace.
  const mc = new MessageChannel();
  mc.port1.onmessage = (m) => {
    const [which, i] = m.data;
    const r = (which ? R.pev : R.ev)[i];
    if (r) r.sync = performance.now() - r.cap;
  };
  const capMove = (e) => {
    const rec = { ts: e.timeStamp, cap: performance.now(), x: e.clientX, y: e.clientY, sync: -1 };
    const arr = e.type === "mousemove" ? R.ev : R.pev;
    arr.push(rec);
    mc.port2.postMessage([e.type === "mousemove" ? 0 : 1, arr.length - 1]);
  };
  const capDown = (e) => {
    R.down = { ts: e.timeStamp, x: e.clientX, y: e.clientY, dom0: readDom() };
    R.ev.push({ ts: e.timeStamp, cap: performance.now(), x: e.clientX, y: e.clientY, sync: 0 });
  };
  window.addEventListener("mousemove", capMove, { capture: true });
  window.addEventListener("pointermove", capMove, { capture: true });
  window.addEventListener("mousedown", capDown, { capture: true });
  let prevT = 0, seen = 0, moved = false;
  const loop = (t) => {
    if (R.done) return;
    const cb0 = performance.now();
    const dom = readDom();
    const f = { t, cb: cb0 - t, dt: prevT ? t - prevT : 0, n: R.ev.length - seen, lag: -1, age: -1, dom };
    prevT = t;
    for (let i = seen; i < R.ev.length; i++) R.q.push(cb0 - R.ev[i].ts);
    seen = R.ev.length;
    if (R.down) {
      const dx = dom[0] - R.down.dom0[0], dy = dom[1] - R.down.dom0[1];
      if (Math.abs(dx) + Math.abs(dy) > 0.5) moved = true;
      const px = R.down.x + dx, py = R.down.y + dy;
      const latest = R.ev[R.ev.length - 1];
      f.lag = Math.hypot(latest.x - px, latest.y - py);
      if (moved) {
        for (let i = R.ev.length - 1; i >= 0; i--) {
          if (Math.hypot(R.ev[i].x - px, R.ev[i].y - py) <= 1.0) { f.age = cb0 - R.ev[i].ts; break; }
        }
      }
      f.moved = moved;
    }
    R.frames.push(f);
    requestAnimationFrame(loop);
  };
  requestAnimationFrame(loop);
  window.__rec = {
    dom: readDom,
    stop() {
      R.done = true;
      window.removeEventListener("mousemove", capMove, { capture: true });
      window.removeEventListener("pointermove", capMove, { capture: true });
      window.removeEventListener("mousedown", capDown, { capture: true });
      mc.port1.close();
      return {
        raw: { down: R.down, ev: R.ev.map((e) => [e.ts, e.x, e.y]), frames: R.frames.map((f) => [f.t, ...(f.dom ?? [])]) },
        frames: R.frames.map((f) => [f.t, f.cb, f.dt, f.n, f.lag, f.age, f.moved ? 1 : 0]),
        q: R.q,
        mm: R.ev.slice(1).map((e) => [e.cap - e.ts, e.sync]),
        pm: R.pev.map((e) => [e.cap - e.ts, e.sync]),
        nPointer: R.pev.length,
      };
    },
  };
}
await evaluate(`(${recorderMain.toString()})(${JSON.stringify(SCENARIO)}, ${JSON.stringify(pick.id ?? null)})`);
const dom0 = await evaluate(`window.__rec.dom()`);
const metricMap = async () => Object.fromEntries((await send("Performance.getMetrics")).metrics.map((m) => [m.name, m.value]));
stage("armed");

// ---- gesture ---------------------------------------------------------------------
const { w, h } = pick;
const AX = Math.min(150, w * 0.12), AY = Math.min(70, h * 0.08);
const posAt = (ms) => [Math.round(pick.x + AX * Math.sin((2 * Math.PI * ms) / 1100)), Math.round(pick.y + AY * Math.sin((2 * Math.PI * ms) / 1700))];
const react0 = injected ? await evaluate(reactSnapshotExpr) : { c: 0, f: 0, n: {} };
const m0 = await metricMap();
if (DO_PROFILE) { await send("Profiler.setSamplingInterval", { interval: 1000 }); await send("Profiler.start"); }
if (DO_TRACE) {
  await send("Tracing.start", {
    transferMode: "ReportEvents",
    traceConfig: {
      recordMode: "recordAsMuchAsPossible",
      // LOOM_TRACE_HEAVY=1 adds cc, gpu and disabled-by-default-devtools.timeline (RasterTask,
      // every function call): measured, the flush at Tracing.end then exceeds 2.6s, which
      // does not fit the 10s run budget. LOOM_TRACE_CATS=a,b,c replaces the list outright.
      includedCategories: process.env.LOOM_TRACE_CATS
        ? process.env.LOOM_TRACE_CATS.split(",")
        : ["latencyInfo", "input", "benchmark", "viz", "devtools.timeline", "toplevel", "latency", ...(process.env.LOOM_TRACE_HEAVY === "1" ? ["cc", "gpu", "disabled-by-default-devtools.timeline"] : [])],
    },
  });
}
stage("profiler+trace started");
const gestureWallStart = Date.now();
await send("Input.dispatchMouseEvent", { type: "mouseMoved", x: pick.x, y: pick.y, button: "none", buttons: 0 });
await send("Input.dispatchMouseEvent", { type: "mousePressed", x: pick.x, y: pick.y, button: "left", buttons: 1, clickCount: 1 });
stage("pressed");
const sendGaps = [];
const inflight = [];
{
  const start = performance.now();
  let next = start, lastSend = start;
  for (;;) {
    const now = performance.now();
    if (now - start > SECONDS * 1000) break;
    if (now >= next) {
      const [x, y] = posAt(now - start);
      inflight.push(send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, button: "left", buttons: 1 }).catch(() => {}));
      sendGaps.push(now - lastSend); lastSend = now;
      next = now - next > 2 * CADENCE ? now + CADENCE : next + CADENCE;
    } else await new Promise((r) => setImmediate(r));
  }
}
const [ex, ey] = posAt(SECONDS * 1000);
await send("Input.dispatchMouseEvent", { type: "mouseReleased", x: ex, y: ey, button: "left", buttons: 0, clickCount: 1 });
stage("released");
await Promise.allSettled(inflight);
const gestureSec = (Date.now() - gestureWallStart) / 1000;
await sleep(60);
const dom1 = await evaluate(`window.__rec.dom()`);
const rec = await evaluate(`window.__rec.stop()`);
const m1 = await metricMap();
const react1 = injected ? await evaluate(reactSnapshotExpr) : { c: 0, f: 0, n: {} };
let prof = null;
stage("recorder stopped");
if (DO_PROFILE) prof = (await send("Profiler.stop")).profile;
stage("profiler stopped");
if (DO_TRACE) {
  const done = new Promise((r) => (traceDone = r));
  await send("Tracing.end");
  stage("tracing ended");
  await done;
}
stage("collected");
if (DONE_FILE) fs.writeFileSync(DONE_FILE, String(Date.now() - T0));
ws.close();

// ================= everything below runs after the caller may have killed Loom ====
const moved = Math.hypot(dom1[0] - dom0[0], dom1[1] - dom0[1]);
const frames = rec.frames.map(([t, cb, dt, n, lag, age, mv]) => ({ t, cb, dt, n, lag, age, mv }));
const active = frames.filter((f) => f.mv); // frames after the DOM first moved
const wall = gestureSec;
const dm = (k) => (((m1[k] ?? 0) - (m0[k] ?? 0)) / wall) * 100;
const stat = {
  inputToRaf: row(rec.q),
  age: row(active.filter((f) => f.age >= 0).map((f) => f.age)),
  spatialLagPx: row(active.map((f) => f.lag)),
  rafIntervalMs: row(frames.slice(2).map((f) => f.dt)),
  rafCallbackLateMs: row(frames.map((f) => f.cb)),
  queueDelayMs: row(rec.mm.map((e) => e[0])),
  syncMousemoveMs: row(rec.mm.filter((e) => e[1] >= 0).map((e) => e[1])),
  syncPointermoveMs: row(rec.pm.filter((e) => e[1] >= 0).map((e) => e[1])),
  eventsPerFrame: { mean: frames.reduce((a, f) => a + f.n, 0) / Math.max(1, frames.length), max: Math.max(0, ...frames.map((f) => f.n)) },
};
const react = {
  commitsPerSec: (react1.c - react0.c) / wall,
  fibersPerSec: (react1.f - react0.f) / wall,
  top: Object.entries(react1.n).map(([k, v]) => [k, v - (react0.n[k] ?? 0)]).filter(([, v]) => v > 0).sort((a, b) => b[1] - a[1]).slice(0, 6).map(([k, v]) => `${k}:${(v / wall).toFixed(0)}/s`),
};
const mainBusy = { busyPct: dm("TaskDuration"), scriptPct: dm("ScriptDuration"), layoutPct: dm("LayoutDuration"), stylePct: dm("RecalcStyleDuration") };

// ---- CPU profile: self and inclusive time, mapped back through the source map ------
function profileTops(profile, topN) {
  const require = createRequire(path.join(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "ui", "package.json"));
  let SMC = null;
  try { SMC = require("source-map-js").SourceMapConsumer; } catch {}
  const distAssets = path.join(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "ui", "dist", "assets");
  const consumers = new Map();
  const consumerFor = (url) => {
    const base = (url || "").split("/").pop();
    if (!SMC || !/^index-.*\.js$/.test(base)) return null;
    if (!consumers.has(base)) {
      let cons = null;
      try { cons = new SMC(JSON.parse(fs.readFileSync(path.join(distAssets, base + ".map"), "utf8"))); } catch {}
      consumers.set(base, cons);
    }
    return consumers.get(base);
  };
  const label = new Map();
  const nameOf = (node) => {
    const cf = node.callFrame;
    const key = `${cf.url}|${cf.lineNumber}|${cf.columnNumber}|${cf.functionName}`;
    if (label.has(key)) return label.get(key);
    let out = `${cf.functionName || "(anon)"} ${(cf.url || "").split("/").pop()}:${cf.lineNumber + 1}`;
    const cons = consumerFor(cf.url);
    if (cons) {
      const o = cons.originalPositionFor({ line: cf.lineNumber + 1, column: cf.columnNumber });
      if (o.source) {
        let snip = "";
        try { snip = (cons.sourceContentFor(o.source, true)?.split("\n")[o.line - 1] ?? "").trim().slice(0, 48); } catch {}
        const src = o.source.replace(/^.*node_modules\//, "nm/").replace(/^(\.\.\/)+/, "").split("/").slice(-2).join("/");
        out = `${cf.functionName || "(anon)"} ${src}:${o.line} | ${snip}`;
      }
    }
    label.set(key, out);
    return out;
  };
  const byId = new Map(profile.nodes.map((n) => [n.id, n]));
  const parent = new Map();
  for (const n of profile.nodes) for (const ch of n.children ?? []) parent.set(ch, n.id);
  const self = new Map(), incl = new Map();
  let total = 0;
  profile.samples.forEach((id, i) => {
    const dt = profile.timeDeltas[i] ?? 0;
    total += dt;
    const seenKeys = new Set();
    for (let cur = id, d = 0; cur !== undefined && d < 400; cur = parent.get(cur), d++) {
      const k = nameOf(byId.get(cur));
      if (d === 0) self.set(k, (self.get(k) ?? 0) + dt);
      if (!seenKeys.has(k)) { seenKeys.add(k); incl.set(k, (incl.get(k) ?? 0) + dt); }
    }
  });
  const fmt = (m, skipRoots) => [...m.entries()]
    .filter(([k]) => !skipRoots || !/^\((root|program)\)/.test(k))
    .sort((a, b) => b[1] - a[1]).slice(0, topN)
    .map(([k, v]) => `${((v / total) * 100).toFixed(1).padStart(5)}%  ${k}`);
  return { totalMs: total / 1000, self: fmt(self, false), inclusive: fmt(incl, true) };
}
const js = prof ? profileTops(prof, 15) : null;

// ---- trace analysis ------------------------------------------------------------------
function analyzeTrace(evs) {
  if (!evs.length) return null;
  const tname = new Map(), pname = new Map();
  for (const e of evs) if (e.ph === "M") {
    if (e.name === "thread_name") tname.set(`${e.pid}:${e.tid}`, e.args.name);
    if (e.name === "process_name") pname.set(e.pid, e.args.name);
  }
  const key = (e) => `${e.pid}:${e.tid}`;
  const X = evs.filter((e) => e.ph === "X" && e.dur !== undefined);
  const isRun = (e) => e.name === "RunTask" || e.name === "ThreadControllerImpl::RunTask";
  const push = (m, k, v) => { if (!m.has(k)) m.set(k, []); m.get(k).push(v); };
  const out = { eventCount: evs.length, counts: {}, eventLatency: {}, eventLatencyPresented: {}, stages: {}, mainPerFrame: {}, eventDispatch: {}, threads: {}, gpuTop: [] };

  // ---- EventLatency: nested async b/e (or complete events), grouped by event_type ----
  const ae = evs.filter((e) => e.ph === "b" || e.ph === "e").sort((a, b) => a.ts - b.ts);
  const stacks = new Map();
  const roots = [];
  for (const e of ae) {
    const id = e.id ?? e.id2?.local ?? e.id2?.global ?? "";
    const sk = `${e.pid}|${e.scope ?? ""}|${id}`;
    if (e.ph === "b") {
      if (!stacks.has(sk)) stacks.set(sk, []);
      stacks.get(sk).push(e);
    } else {
      const st = stacks.get(sk); if (!st?.length) continue;
      let i = st.length - 1; while (i >= 0 && st[i].name !== e.name) i--;
      if (i < 0) continue;
      const b = st.splice(i)[0];
      const dur = (e.ts - b.ts) / 1000;
      if (b.name === "EventLatency") {
        b.__type = b.args?.event_latency?.event_type ?? e.args?.event_latency?.event_type ?? "?";
        roots.push({ type: b.__type, ts: b.ts, dur, node: b });
      } else if (st.length && st[0].name === "EventLatency") (st[0].__stages ??= []).push([b.name, dur]);
    }
  }
  for (const e of X) if (e.name === "EventLatency") roots.push({ type: e.args?.event_latency?.event_type ?? "?", ts: e.ts, dur: e.dur / 1000, node: e });
  const lat = new Map(), latP = new Map(), stg = new Map();
  for (const r of roots) {
    push(lat, r.type, r.dur);
    if (r.dur > 2) push(latP, r.type, r.dur);
    for (const [n, d] of r.node.__stages ?? []) push(stg, n, d);
  }
  const sumRow = (m) => Object.fromEntries([...m.entries()].map(([k, v]) => [k, { n: v.length, p50: pct(v, 0.5), p95: pct(v, 0.95), max: Math.max(...v) }]));
  out.eventLatency = sumRow(lat);
  out.eventLatencyPresented = sumRow(latP); // events whose own latency is >2ms: coalesced events are reported with ~0
  out.stages = sumRow(stg);
  if (!roots.length) {
    const names = new Map();
    for (const e of ae) if (e.ph === "b") names.set(e.name, (names.get(e.name) ?? 0) + 1);
    out.noEventLatencyAsyncNames = [...names.entries()].sort((a, b) => b[1] - a[1]).slice(0, 15);
  }

  // ---- gesture window: first MOUSE_PRESSED to last MOUSE_RELEASED (event generation times) ----
  const pressed = roots.filter((r) => /PRESSED/.test(r.type)).map((r) => r.ts), released = roots.filter((r) => /RELEASED/.test(r.type)).map((r) => r.ts);
  const allTs = roots.map((r) => r.ts);
  const w0 = pressed.length ? Math.min(...pressed) : allTs.length ? Math.min(...allTs) : Math.min(...X.map((e) => e.ts));
  const w1 = released.length ? Math.max(...released) : allTs.length ? Math.max(...allTs) : Math.max(...X.map((e) => e.ts));
  const spanMs = (w1 - w0) / 1000;
  const inWin = (e) => e.ts >= w0 && e.ts <= w1;
  out.spanMs = spanMs;

  // ---- renderer main thread: CrRendererMain with the most EventDispatch/FunctionCall time ----
  const fc = new Map();
  for (const e of X) if ((e.name === "FunctionCall" || e.name === "EventDispatch") && /CrRendererMain/.test(tname.get(key(e)) ?? "")) fc.set(key(e), (fc.get(key(e)) ?? 0) + e.dur);
  let mainKey = [...fc.entries()].sort((a, b) => b[1] - a[1])[0]?.[0];
  if (!mainKey) {
    const rc = new Map();
    for (const e of X) if (isRun(e) && /CrRendererMain/.test(tname.get(key(e)) ?? "")) rc.set(key(e), (rc.get(key(e)) ?? 0) + e.dur);
    mainKey = [...rc.entries()].sort((a, b) => b[1] - a[1])[0]?.[0];
  }
  out.mainThread = mainKey ? `${pname.get(+mainKey.split(":")[0]) ?? "?"}/${tname.get(mainKey)}` : null;
  const mainPid = mainKey ? +mainKey.split(":")[0] : null;

  // ---- frames presented ----
  const countName = (name, ph) => evs.filter((e) => e.name === name && (ph ? e.ph === ph : true) && inWin(e)).length;
  out.counts = {
    "Graphics.Pipeline.DrawAndSwap(b)": countName("Graphics.Pipeline.DrawAndSwap", "b"),
    "Display::DrawAndSwap": countName("Display::DrawAndSwap"),
    "PipelineReporter(b)": countName("PipelineReporter", "b"),
    "DrawFrame": countName("DrawFrame"),
    "pageRafFrames": frames.length,
  };
  out.presented = out.counts["Graphics.Pipeline.DrawAndSwap(b)"] || out.counts["Display::DrawAndSwap"] || out.counts["PipelineReporter(b)"] || out.counts["DrawFrame"] || 0;

  // ---- main-thread tasks and per-frame phase cost ----
  const nf = Math.max(1, frames.length);
  if (mainKey) {
    const mx = X.filter((e) => key(e) === mainKey && inWin(e));
    const sum = (n) => mx.filter((e) => e.name === n).reduce((a, e) => a + e.dur, 0) / 1000;
    const tasks = mx.filter(isRun).map((e) => e.dur / 1000);
    out.mainPerFrame = {
      runTaskMsPerRafFrame: tasks.reduce((a, b) => a + b, 0) / nf,
      runTaskBusyPct: (tasks.reduce((a, b) => a + b, 0) / spanMs) * 100,
      runTaskCount: tasks.length, runTaskP95Ms: pct(tasks, 0.95), runTaskMaxMs: Math.max(0, ...tasks), tasksOver16ms: tasks.filter((t) => t > 16.7).length,
    };
    for (const n of ["FunctionCall", "EventDispatch", "UpdateLayoutTree", "Layout", "PrePaint", "Paint", "Layerize", "UpdateLayerTree", "Commit", "HitTest", "RunMicrotasks", "TimerFire", "FireAnimationFrame"]) {
      const s = sum(n); if (s > 0) out.mainPerFrame[n + "MsPerFrame"] = s / nf;
    }
    const raster = X.filter((e) => e.pid === mainPid && inWin(e) && e.name === "RasterTask");
    if (raster.length) out.mainPerFrame.RasterTaskMsPerFrame_allThreads = raster.reduce((a, e) => a + e.dur, 0) / 1000 / nf;
    // per-type input handler time (the real synchronous cost of the handlers, from EventDispatch)
    const ed = new Map();
    for (const e of mx) if (e.name === "EventDispatch") push(ed, e.args?.data?.type ?? "?", e.dur / 1000);
    out.eventDispatch = Object.fromEntries([...ed.entries()].filter(([, v]) => v.length >= 3).sort((a, b) => b[1].length - a[1].length).slice(0, 5).map(([k, v]) => [k, { n: v.length, p50: pct(v, 0.5), p95: pct(v, 0.95), max: Math.max(...v) }]));
  }

  // ---- thread busy (any RunTask flavour present) and GPU ----
  const busyBy = new Map();
  for (const e of X) if (inWin(e) && isRun(e)) {
    const nm = `${(pname.get(e.pid) ?? e.pid)}/${tname.get(key(e)) ?? e.tid}`;
    busyBy.set(nm, (busyBy.get(nm) ?? 0) + e.dur);
  }
  out.threads = Object.fromEntries([...busyBy.entries()].sort((a, b) => b[1] - a[1]).slice(0, 7).map(([k, v]) => [k, +(v / 1000 / spanMs * 100).toFixed(1)]));
  const gpuKeys = [...tname.entries()].filter(([, n]) => /CrGpuMain|VizCompositor/.test(n)).map(([k]) => k);
  out.gpuBusyMs = X.filter((e) => inWin(e) && gpuKeys.includes(key(e)) && isRun(e)).reduce((a, e) => a + e.dur, 0) / 1000;
  out.gpuBusyPctOfSpan = (out.gpuBusyMs / spanMs) * 100;
  const gpuNames = new Map();
  for (const e of X) if (inWin(e) && /CrGpuMain/.test(tname.get(key(e)) ?? "") && !/RunTask/.test(e.name)) gpuNames.set(e.name, (gpuNames.get(e.name) ?? 0) + e.dur);
  out.gpuTop = [...gpuNames.entries()].sort((a, b) => b[1] - a[1]).slice(0, 4).map(([k, v]) => `${k} ${(v / 1000).toFixed(1)}ms`);
  return out;
}
let trace = null;
if (DO_TRACE) { try { trace = analyzeTrace(traceEvents); } catch (e) { trace = { error: String(e.stack ?? e) }; } }

// ---- report ----------------------------------------------------------------------------
const lines = [];
const L = (s) => lines.push(s);
const label = `${SCENARIO} ${PLAYING ? "playing" : "stopped"}${TOGGLES.length ? " [" + TOGGLES.map((t) => t.replace("LOOM_", "")).join(",") + "]" : ""}`;
L(`== drag-latency ${label} | ${size.nodes} nodes ${size.edges} edges (dom ${size.domNodes}/${size.domEdges}${domSynced ? "" : " NOT SYNCED"}) | react hook ${injected ? "on" : "off (LOOM_REACT=1 to count)"} | gesture ${gestureSec.toFixed(2)}s, DOM moved ${moved.toFixed(0)}px`);
L(`   input sent: ${sendGaps.length} events, gap p50 ${f1(pct(sendGaps, 0.5))} p95 ${f1(pct(sendGaps, 0.95))} max ${f1(Math.max(...sendGaps))} ms | stages: ${stages.join(", ")}`);
L(`   frames ${frames.length} (${(frames.length / gestureSec).toFixed(1)} fps), events/frame mean ${stat.eventsPerFrame.mean.toFixed(2)} max ${stat.eventsPerFrame.max}`);
const sr = (n, r) => L(`   ${n.padEnd(34)} p50 ${f1(r.p50).padStart(7)}  p95 ${f1(r.p95).padStart(7)}  max ${f1(r.max).padStart(7)}  (n=${r.n})`);
sr("input->rAF (ms, per event)", stat.inputToRaf);
sr("age of DOM position (ms)", stat.age);
sr("spatial lag vs latest event (px)", stat.spatialLagPx);
sr("rAF interval (ms)", stat.rafIntervalMs);
sr("rAF callback start - frame t (ms)", stat.rafCallbackLateMs);
sr("queue delay ts->capture (ms)", stat.queueDelayMs);
sr("capture->next task mousemove (ms)", stat.syncMousemoveMs);
sr("capture->next task pointermove (ms)", stat.syncPointermoveMs);
L(`   main busy ${f1(mainBusy.busyPct)}% script ${f1(mainBusy.scriptPct)}% layout ${f1(mainBusy.layoutPct)}% style ${f1(mainBusy.stylePct)}%` + (injected ? ` | React commits/s ${f1(react.commitsPerSec)} fibers/s ${f1(react.fibersPerSec)} | ${react.top.join(" ")}` : ""));
if (trace?.error) L("   TRACE ERROR " + trace.error);
else if (trace) {
  L(`-- trace: ${trace.spanMs.toFixed(0)}ms press-to-release window, ${trace.eventCount} events, main thread ${trace.mainThread}; presented frames ${trace.presented} ${JSON.stringify(trace.counts)}`);
  const el = Object.entries(trace.eventLatency).sort((a, b) => b[1].n - a[1].n);
  if (el.length) for (const [k, v] of el) {
    const q = trace.eventLatencyPresented[k];
    L(`   EventLatency ${k.padEnd(20)} all n ${String(v.n).padStart(3)} p50 ${f1(v.p50).padStart(6)} p95 ${f1(v.p95).padStart(6)} max ${f1(v.max).padStart(6)} | >2ms n ${String(q?.n ?? 0).padStart(3)} p50 ${f1(q?.p50).padStart(6)} p95 ${f1(q?.p95).padStart(6)} ms`);
  } else L(`   no EventLatency events. async names: ${JSON.stringify(trace.noEventLatencyAsyncNames)}`);
  const st = Object.entries(trace.stages).sort((a, b) => b[1].p50 - a[1].p50).slice(0, 14);
  if (st.length) L("   stage p50/p95 ms (n): " + st.map(([k, v]) => `${k} ${f1(v.p50)}/${f1(v.p95)}(${v.n})`).join(" | "));
  const mp = trace.mainPerFrame;
  if (mp.runTaskCount !== undefined) {
    L(`   main RunTask: ${f1(mp.runTaskMsPerRafFrame)} ms/frame, busy ${f1(mp.runTaskBusyPct)}%, n ${mp.runTaskCount}, p95 ${f1(mp.runTaskP95Ms)} max ${f1(mp.runTaskMaxMs)}, >16.7ms: ${mp.tasksOver16ms}`);
    L("   main ms/frame: " + Object.entries(mp).filter(([k]) => k.includes("PerFrame") && k !== "runTaskMsPerRafFrame").map(([k, v]) => `${k.replace(/MsPerFrame(_allThreads)?/, "")}${k.includes("allThreads") ? "(all thr)" : ""} ${v.toFixed(2)}`).join(", "));
    L("   EventDispatch handler ms: " + Object.entries(trace.eventDispatch).map(([k, v]) => `${k} p50 ${f1(v.p50)} p95 ${f1(v.p95)} max ${f1(v.max)} (n${v.n})`).join(" | "));
  } else L("   main thread not identified in trace");
  L(`   thread busy % of window: ${JSON.stringify(trace.threads)}`);
  L(`   GPU/viz thread busy ${f1(trace.gpuBusyMs)}ms (${f1(trace.gpuBusyPctOfSpan)}%) ${trace.gpuTop.join("; ")}`);
}
if (js) {
  L(`-- JS self time (profile ${js.totalMs.toFixed(0)}ms)`);
  js.self.forEach((s) => L("   " + s));
  L("-- JS inclusive");
  js.inclusive.slice(0, 12).forEach((s) => L("   " + s));
}
console.log(lines.join("\n"));
fs.writeFileSync(path.join(OUT, `drag-${SCENARIO}.json`), JSON.stringify({ scenario: SCENARIO, playing: PLAYING, toggles: TOGGLES, size: { ...size, ids: undefined }, raw: rec.raw, gestureSec, moved, stat, mainBusy, react, trace, js, stages, sendGaps: row(sendGaps) }, null, 1));
if (prof) fs.writeFileSync(path.join(OUT, `drag-${SCENARIO}.cpuprofile`), JSON.stringify(prof));
process.exit(0);
