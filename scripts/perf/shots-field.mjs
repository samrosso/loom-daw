// Visual parity screenshots of the Signal Field on the playing heavy graph, over CDP.
// Usage: node shots-field.mjs <outDir> <prefix> [scales]
// Launch Loom with WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222
// first (run-perf.ps1 -FieldShots does that). Unlike shots.mjs the field draws
// here. Builds the same light 98-node graph, plays it, then for every entry of
// `scales` (comma-separated field resolution scales applied through
// window.__loomSignalField.tune; "-" leaves the build as is, for a build that
// predates the tune API) writes <prefix>[-s<scale>]-fit.png, -zoom1.png (mid
// zoom), -zoom2.png (zoomed in) and -wire.png (a close-up of one wire's plume).
// Prints the field's stats after each set.
import fs from "node:fs";
import path from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { open, waitForApp } from "./cdp.mjs";

const OUT = process.argv[2] ?? ".";
const PREFIX = process.argv[3] ?? "shot";
const SCALES = (process.argv[4] ?? "-").split(",").filter(Boolean);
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
  await evaluate(`location.reload()`);
  await sleep(2000);
  await waitForApp(c);
  await sleep(2500);
}
const fit = async () => { await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`); await sleep(900); };
await fit();
await call("play");
await sleep(3000);

async function shot(name) {
  const r = await send("Page.captureScreenshot", { format: "png" });
  fs.writeFileSync(path.join(OUT, `${PREFIX}${name}.png`), Buffer.from(r.data, "base64"));
  console.log("wrote", `${PREFIX}${name}.png`);
}
const zoomOf = () => evaluate(`(() => { const m = /scale\\(([\\d.]+)\\)/.exec(document.querySelector('.react-flow__viewport')?.style.transform ?? ''); return m ? +m[1] : 0; })()`);
async function wheelAt(x, y, steps, dir) {
  for (let i = 0; i < steps; i++) {
    await send("Input.dispatchMouseEvent", { type: "mouseWheel", x, y, deltaX: 0, deltaY: dir * 60 });
    await sleep(120);
  }
  await sleep(700);
}
const { w, h } = await evaluate(`({w: innerWidth, h: innerHeight})`);

for (const scale of SCALES) {
  const tag = scale === "-" ? "" : `-s${scale}`;
  if (scale !== "-") await evaluate(`window.__loomSignalField.tune({ scale: ${Number(scale)} })`);
  await evaluate(`window.__loomSignalField?.resetStats()`);

  await fit();
  await sleep(1500);
  console.log("fit zoom", await zoomOf());
  await shot(`${tag}-fit`);

  await wheelAt(w * 0.4, h * 0.35, 12, -1);
  console.log("zoom1", await zoomOf());
  await shot(`${tag}-zoom1`);

  await wheelAt(w * 0.4, h * 0.35, 12, -1);
  console.log("zoom2", await zoomOf());
  await shot(`${tag}-zoom2`);

  // Close-up: the first audio wire at the largest zoom, plume and all.
  await fit();
  const wire = await evaluate(`(() => {
    const e = [...document.querySelectorAll('.react-flow__edge')].find((el) => el.querySelector('path'));
    const r = e.getBoundingClientRect(); return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
  })()`);
  await wheelAt(wire.x, wire.y, 28, -1);
  console.log("wire zoom", await zoomOf());
  await shot(`${tag}-wire`);

  console.log("stats", JSON.stringify(await evaluate(`window.__loomSignalField?.stats() ?? null`)));
}

await call("stop");
c.ws.close();
process.exit(0);
