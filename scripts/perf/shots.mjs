// Visual parity screenshots of the playing heavy graph, over CDP.
// Usage: node shots.mjs <outDir> <prefix>
// Launch Loom with WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222
// first (run-perf.ps1 -Shots does that). Builds the same light 98-node graph
// profile.mjs does, plus an overlapping Compressor-over-Meter pair, plays it,
// and writes <prefix>-fit.png, <prefix>-meter.png, <prefix>-compressor.png,
// <prefix>-lfo-filter.png and <prefix>-overlap.png. The signal field's shader
// draw is made a no-op so the background is plain and images stay comparable.
import fs from "node:fs";
import path from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { open, waitForApp } from "./cdp.mjs";

const OUT = process.argv[2] ?? ".";
const PREFIX = process.argv[3] ?? "shot";
fs.mkdirSync(OUT, { recursive: true });

const c = await open();
const { send, evaluate, call } = c;
await waitForApp(c);

const KINDS = ["oscillator", "filter", "gain", "pan", "stereoutility", "compressor", "meter"];
async function buildGraph(chains) {
  for (let ch = 0; ch < chains; ch++) {
    const ids = [];
    for (let k = 0; k < KINDS.length; k++) {
      const r = await call("addNode", KINDS[k], 100 + k * 330, 100 + ch * 260, 0);
      ids.push(r.newNodeId);
    }
    const lfo = await call("addNode", "lfo", 100 + 330, 100 + ch * 260 - 120, 0);
    const state = await call("getGraphState");
    const node = (id) => state.nodes.find((n) => n.id === id);
    const port = (id, dir, kind) => node(id)?.ports.find((p) => p.direction === dir && p.kind === kind);
    for (let k = 0; k + 1 < ids.length; k++) {
      const a = port(ids[k], "out", "audio"), b = port(ids[k + 1], "in", "audio");
      if (a && b) await call("connectEdge", ids[k], a.id, ids[k + 1], b.id);
    }
    await call("setParam", ids[0], 16, 1);
    const lo = port(lfo.newNodeId, "out", "control"), fi = port(ids[1], "in", "control");
    if (lo && fi) await call("connectEdge", lfo.newNodeId, lo.id, ids[1], fi.id);
  }
}

if ((await evaluate(`document.querySelectorAll('.react-flow__node').length`)) < 90) {
  await buildGraph(12);
  // Overlap case: a Compressor dropped half over chain 0's Meter node.
  await call("addNode", "compressor", 100 + 6 * 330 + 40, 100 + 70, 0);
  // A low threshold so the compressors show real gain reduction.
  for (const n of (await call("getGraphState")).nodes) if (n.kind === "compressor") await call("setParam", n.id, 1, -45);
  await evaluate(`location.reload()`);
  await sleep(2000);
  await waitForApp(c);
  await sleep(2500);
}
await evaluate(`(() => { const P = WebGL2RenderingContext.prototype; P.__origDraw ??= P.drawArrays; P.drawArrays = function () {}; })()`);
const fit = async () => { await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`); await sleep(900); };
await fit();
await call("play");
await sleep(3000);

async function shot(name, clip) {
  const r = await send("Page.captureScreenshot", { format: "png", ...(clip ? { clip: { ...clip, scale: 1 } } : {}) });
  fs.writeFileSync(path.join(OUT, `${PREFIX}-${name}.png`), Buffer.from(r.data, "base64"));
  console.log("wrote", `${PREFIX}-${name}.png`);
}

// Rect (CSS px) of the first node whose DOM contains `selector`; `nth` picks which.
const rectOf = (selector, nth = 0) => evaluate(`(() => {
  const nodes = [...document.querySelectorAll('.react-flow__node')].filter((n) => n.querySelector(${JSON.stringify(selector)}));
  const n = nodes[${nth}]; if (!n) return null;
  const r = n.getBoundingClientRect(); return { x: r.x, y: r.y, width: r.width, height: r.height, id: n.dataset.id };
})()`);

// Zooms with the wheel around a point until `selector`'s node is `targetW` CSS px wide.
async function zoomTo(selector, nth, targetW) {
  let prev = 0;
  for (let i = 0; i < 80; i++) {
    const r = await rectOf(selector, nth);
    if (!r) throw new Error("no node for " + selector);
    // maxZoom is 2: stop once the width no longer grows.
    if (r.width >= targetW || r.width <= prev + 0.5) return r;
    prev = r.width;
    await send("Input.dispatchMouseEvent", { type: "mouseWheel", x: r.x + 3, y: r.y + 3, deltaX: 0, deltaY: -60 });
    await sleep(250);
  }
  throw new Error("zoom did not converge for " + selector);
}

await shot("fit");

const pad = 24;
async function crop(name, selector, nth, targetW, also) {
  await fit();
  let r = await zoomTo(selector, nth, targetW);
  await sleep(600);
  r = await rectOf(selector, nth);
  let box = { x: r.x, y: r.y, width: r.width, height: r.height };
  if (also) {
    const o = await rectOf(also.selector, also.nth ?? 0);
    const x0 = Math.min(box.x, o.x), y0 = Math.min(box.y, o.y);
    const x1 = Math.max(box.x + box.width, o.x + o.width), y1 = Math.max(box.y + box.height, o.y + o.height);
    box = { x: x0, y: y0, width: x1 - x0, height: y1 - y0 };
  }
  const clip = { x: Math.max(0, box.x - pad), y: Math.max(0, box.y - pad), width: box.width + 2 * pad, height: box.height + 2 * pad };
  await shot(name, clip);
}

await crop("meter", ".advanced-db-meter__target-layer", 3, 420);
await crop("compressor", ".compressor-node__gr-meter", 3, 420);
// An LFO plus the Filter it modulates, both in one crop.
await crop("lfo-filter", ".lfo-node__visualizer", 0, 300, { selector: ".filter-node", nth: 0 });
// The overlap pair: chain 0's Meter node with the extra Compressor on top of it.
const pair = await evaluate(`(() => {
  const nodes = [...document.querySelectorAll('.react-flow__node')];
  const meters = nodes.filter((n) => n.querySelector('.advanced-db-meter__target-layer'));
  const comps = nodes.filter((n) => n.querySelector('.compressor-node__gr-meter'));
  for (let i = 0; i < meters.length; i++) for (let j = 0; j < comps.length; j++) {
    const a = meters[i].getBoundingClientRect(), b = comps[j].getBoundingClientRect();
    if (a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom) return { i, j };
  }
  return null;
})()`);
if (!pair) throw new Error("no overlapping meter/compressor pair found");
await crop("overlap", ".advanced-db-meter__target-layer", pair.i, 420, { selector: ".compressor-node__gr-meter", nth: pair.j });

await call("stop");
c.ws.close();
process.exit(0);
