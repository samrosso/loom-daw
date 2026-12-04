// Records a devtools timeline trace + CPU profile of the already-loaded heavy
// graph while playing, and summarizes where main-thread time goes.
// Usage: node trace.mjs <outDir> [reload=1] [label]
import fs from "node:fs";
import path from "node:path";

const OUT = process.argv[2] ?? ".";
const RELOAD = (process.argv[3] ?? "1") === "1";
const LABEL = process.argv[4] ?? "trace";
// Mode (argv[5]): "visible" traces as is. "hidden" injects what
// 06-playing-graph-hidden uses: the field canvas and the whole React Flow
// renderer are display:none and the field's shader draw is a no-op (display:none
// alone leaves the WebGL context drawing). "field-off" keeps the graph visible
// and only makes the shader draw a no-op, like 08-playing-field-draw-off.
const MODE = process.argv[5] ?? "visible";
const NO_GL_DRAW = `(() => { const P = WebGL2RenderingContext.prototype; P.__origDraw ??= P.drawArrays; P.drawArrays = function () {}; })()`;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const list = await (await fetch("http://127.0.0.1:9222/json")).json();
const ws = new WebSocket(list.find((t) => t.type === "page").webSocketDebuggerUrl);
await new Promise((r) => ws.addEventListener("open", r));
let seq = 0;
const pending = new Map();
const traceEvents = [];
let traceDone;
ws.addEventListener("message", (m) => {
  const msg = JSON.parse(m.data);
  if (msg.id && pending.has(msg.id)) {
    const { res, rej } = pending.get(msg.id);
    pending.delete(msg.id);
    msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
  } else if (msg.method === "Tracing.dataCollected") traceEvents.push(...msg.params.value);
  else if (msg.method === "Tracing.tracingComplete") traceDone?.();
});
const send = (method, params = {}) =>
  new Promise((res, rej) => {
    const id = ++seq;
    pending.set(id, { res, rej });
    ws.send(JSON.stringify({ id, method, params }));
  });
const evaluate = async (expression) => {
  const r = await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails));
  return r.result.value;
};
const call = (name, ...params) =>
  evaluate(`new Promise((r) => {
    const id = 2e9 + Math.floor(Math.random() * 1e6);
    const tok = window.__JUCE__.backend.addEventListener("__juce__complete", ({promiseId, result}) => {
      if (promiseId === id) { window.__JUCE__.backend.removeEventListener(tok); r(result); }
    });
    window.__JUCE__.backend.emitEvent("__juce__invoke", { name: ${JSON.stringify(name)}, params: ${JSON.stringify(params)}, resultId: id });
  })`);

if (RELOAD) {
  await evaluate("location.reload()");
  await sleep(2000);
  for (let i = 0; i < 60; i++) {
    try { if (await evaluate(`document.querySelectorAll('.react-flow__node').length > 50`)) break; } catch {}
    await sleep(500);
  }
  await sleep(1500);
  await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`);
  await sleep(500);
}
if (MODE === "hidden") {
  await evaluate(`(() => { const s = document.createElement("style"); s.textContent = "canvas, .react-flow__renderer { display: none !important; }"; document.head.appendChild(s); })()`);
}
if (MODE === "hidden" || MODE === "field-off") await evaluate(NO_GL_DRAW);
await call("play");
await sleep(1500);

// Tick-batch payload size: hook the event layer for 3s.
const tick = await evaluate(`new Promise((r) => {
  let n = 0, bytes = 0, maxBytes = 0;
  const tok = window.__JUCE__.backend.addEventListener("tick-batch", (p) => {
    const s = JSON.stringify(p).length; n++; bytes += s; maxBytes = Math.max(maxBytes, s);
  });
  setTimeout(() => { window.__JUCE__.backend.removeEventListener(tok); r({ perSec: n / 3, avgKB: +(bytes / Math.max(n,1) / 1024).toFixed(1), maxKB: +(maxBytes / 1024).toFixed(1) }); }, 3000);
})`);
console.log("tick-batch", JSON.stringify(tick));

await send("Profiler.enable");
await send("Profiler.setSamplingInterval", { interval: 200 });
await send("Tracing.start", {
  transferMode: "ReportEvents",
  traceConfig: { includedCategories: ["devtools.timeline", "disabled-by-default-devtools.timeline", "blink", "cc", "gpu", "v8"], recordMode: "recordAsMuchAsPossible" },
});
await send("Profiler.start");
await sleep(6000);
const prof = (await send("Profiler.stop")).profile;
const done = new Promise((r) => (traceDone = r));
await send("Tracing.end");
await done;
await call("stop");
fs.writeFileSync(path.join(OUT, `${LABEL}.cpuprofile`), JSON.stringify(prof));
fs.writeFileSync(path.join(OUT, `${LABEL}.trace.json`), JSON.stringify({ traceEvents }));

// Find the renderer main thread: the one carrying the most FunctionCall time.
const complete = traceEvents.filter((e) => e.ph === "X" && e.dur);
const byThread = new Map();
for (const e of complete) if (e.name === "FunctionCall" || e.name === "RunTask") {
  const k = `${e.pid}:${e.tid}`; byThread.set(k, (byThread.get(k) ?? 0) + (e.name === "FunctionCall" ? e.dur : 0));
}
const threadNames = new Map(traceEvents.filter((e) => e.name === "thread_name").map((e) => [`${e.pid}:${e.tid}`, e.args.name]));
const mainKey = [...byThread.entries()].sort((a, b) => b[1] - a[1])[0][0];
console.log("main thread", mainKey, threadNames.get(mainKey));

// Self time per event name on the main thread (subtract direct children).
function selfTimes(key) {
  const evs = complete.filter((e) => `${e.pid}:${e.tid}` === key).sort((a, b) => a.ts - b.ts || b.dur - a.dur);
  const self = new Map();
  const stack = [];
  for (const e of evs) {
    while (stack.length && stack.at(-1).ts + stack.at(-1).dur <= e.ts) stack.pop();
    const parent = stack.at(-1);
    if (parent) parent.childDur = (parent.childDur ?? 0) + e.dur;
    stack.push(e);
  }
  for (const e of evs) self.set(e.name, (self.get(e.name) ?? 0) + Math.max(0, e.dur - (e.childDur ?? 0)));
  return [...self.entries()].sort((a, b) => b[1] - a[1]);
}
const fmt = (rows, total) => rows.slice(0, 18).map(([n, us]) => `${(us / 1000).toFixed(0).padStart(6)} ms  ${((us / total) * 100).toFixed(1).padStart(5)}%  ${n}`).join("\n");
const span = 6e6;
console.log("--- main thread self time over 6s ---\n" + fmt(selfTimes(mainKey), span));

// Other busy threads (compositor, raster, GPU).
const perThread = new Map();
for (const e of complete) { const k = `${e.pid}:${e.tid}`; perThread.set(k, (perThread.get(k) ?? 0) + 0); }
const busy = [...perThread.keys()].map((k) => {
  const top = complete.filter((e) => `${e.pid}:${e.tid}` === k && (e.name === "ThreadControllerImpl::RunTask" || e.name === "RunTask"));
  return [k, top.reduce((a, e) => a + e.dur, 0)];
}).sort((a, b) => b[1] - a[1]).slice(0, 6);
console.log("--- busiest threads (RunTask total) ---");
for (const [k, us] of busy) console.log(`${(us / 1000).toFixed(0).padStart(6)} ms  ${threadNames.get(k) ?? "?"} (${k})`);

// Frames
const frames = traceEvents.filter((e) => e.name === "DrawFrame" || e.name === "BeginFrame").length;
console.log("DrawFrame+BeginFrame events", frames);

// JS self time with readable names.
const byId = new Map(prof.nodes.map((n) => [n.id, n]));
const selfJs = new Map();
const tot = prof.timeDeltas.reduce((a, b) => a + b, 0);
prof.samples.forEach((id, i) => {
  const cf = byId.get(id).callFrame;
  const k = `${cf.functionName || "(anon)"} ${(cf.url || "").split("/").pop()}:${cf.lineNumber + 1}`;
  selfJs.set(k, (selfJs.get(k) ?? 0) + (prof.timeDeltas[i] ?? 0));
});
console.log("--- JS self time ---");
for (const [k, v] of [...selfJs.entries()].sort((a, b) => b[1] - a[1]).slice(0, 25)) console.log(`${((v / tot) * 100).toFixed(1).padStart(5)}%  ${k}`);

ws.close();
process.exit(0);
