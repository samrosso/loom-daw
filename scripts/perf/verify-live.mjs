// Liveness check for the UI's tick-rate visuals. Launch Loom with
// WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222 first
// (run-perf.ps1 -Verify does that).
//
// Builds a small graph with real signal, plays it, then samples the live
// overlay's debug API (window.__loomLiveOverlay.stats(): per-slot draw counts
// and last drawn values) every 250ms for two seconds and asserts that each
// category of live visual keeps changing. Its job is to catch a visual that
// froze because its data path or its slot was rewired, which a frame-rate
// benchmark cannot see.
//
// Categories (slot kinds): dB meters (Meter node and Mixer strip), the Meter
// node's own digits, the compressor GR gauge, the Filter spectrum, LFO and Curve
// LFO playheads, the piano roll / sequencer playhead, the knob modulation dot,
// the wire layer's levels, and, after switching the Meter node's tab, the
// Spectrum, Scope, Goniometer, Loudness and Correlation views. The toolbar's
// transport time and beat indicator stay DOM (outside the canvas) and are
// checked there. One docked editor panel (the Custom Curve editor) proves the
// DOM fallback path: its playhead is a DOM write, not an overlay slot.
//
// Not asserted live: Recorder, MidiRecorder and Resampler elapsed text and
// capture waveforms, the Sampler and AudioLoop playheads and the Envelope
// playhead. Each needs recorded audio, a loaded sample or notes, and arming a
// recorder writes a file. They are covered by verify-renders (they mount and
// render nothing per tick) and by the visual parity pass.
//
// Also checks DOM stillness: a MutationObserver over .react-flow__nodes during
// two seconds of steady playback must see zero mutations.
//
// Usage: node verify-live.mjs
// Exit code 0 when every item passes, 1 when any fails, 2 on a harness error.
import { setTimeout as sleep } from "node:timers/promises";
import { open, waitForApp } from "./cdp.mjs";

const SAMPLES = 9;
const SAMPLE_INTERVAL_MS = 250;

const results = [];
function report(name, pass, detail) {
  results.push({ name, pass });
  console.log(`${pass ? "PASS" : "FAIL"}  ${name}  ${detail}`);
}
const distinct = (xs) => new Set(xs.filter((x) => x !== null && x !== undefined).map((x) => JSON.stringify(x))).size;

async function main() {
  const c = await open();
  const { evaluate, call } = c;
  await waitForApp(c);

  // The app launches on a blank unsaved project, which run-perf.ps1 -Verify
  // relies on: nothing else is in the graph.
  // oscillator > gain > filter > compressor > meter, an LFO modulating the gain's
  // level and the filter's first continuous param (so wires and meters move and
  // the filter knob shows a modulation dot), a Custom Curve LFO, and a sequencer
  // feeding a piano roll for the playhead.
  const ids = {};
  const kinds = ["oscillator", "gain", "filter", "compressor", "meter", "lfo", "curveLfo", "sequencer", "pianoroll"];
  for (const [i, kind] of kinds.entries()) {
    ids[kind] = (await call("addNode", kind, 100 + (i % 5) * 330, 100 + Math.floor(i / 5) * 420, 0)).newNodeId;
  }

  const paramNamed = async (nodeId, re) => {
    const state = await call("getGraphState");
    const node = state.nodes.find((n) => n.id === nodeId);
    const p = node.params.find((q) => re.test(q.name) && !q.stepped);
    if (!p) throw new Error(`node ${nodeId}: no continuous param matching ${re}`);
    return p;
  };
  const gainParam = await paramNamed(ids.gain, /gain|level/i);
  const cutoffParam = await paramNamed(ids.filter, /cutoff|freq/i);
  await call("setControlTarget", ids.gain, gainParam.id, true);
  await call("setControlTarget", ids.filter, cutoffParam.id, true);

  const state = await call("getGraphState");
  const node = (id) => state.nodes.find((n) => n.id === id);
  const port = (id, dir, kind, mapped) =>
    node(id).ports.find((p) => p.direction === dir && p.kind === kind && (mapped === undefined || p.id === mapped));
  // The blank project already has a Mixer wired into Output. Cut that edge so
  // nothing reaches the speakers, and feed the Mixer from the meter instead:
  // its first input strip then has a real signal to meter.
  const mixer = state.nodes.find((n) => n.kind === "mixer");
  const mixerOutEdge = state.edges.find((e) => e.fromNode === mixer.id);
  if (mixerOutEdge) await call("disconnectEdge", mixerOutEdge.id);
  ids.mixer = mixer.id;
  const chain = ["oscillator", "gain", "filter", "compressor", "meter"];
  for (let k = 0; k + 1 < chain.length; k++) {
    await call("connectEdge", ids[chain[k]], port(ids[chain[k]], "out", "audio").id, ids[chain[k + 1]], port(ids[chain[k + 1]], "in", "audio").id);
  }
  await call("connectEdge", ids.meter, port(ids.meter, "out", "audio").id, ids.mixer, port(ids.mixer, "in", "audio").id);
  const lfoOut = port(ids.lfo, "out", "control");
  for (const [kind, param] of [["gain", gainParam], ["filter", cutoffParam]]) {
    const inPort = port(ids[kind], "in", "control", node(ids[kind]).params.find((q) => q.id === param.id).mappedControlPort);
    const edgeId = await call("connectEdge", ids.lfo, lfoOut.id, ids[kind], inPort.id);
    await call("setEdgeAmount", edgeId, 1);
  }
  // 3 Hz so the LFO sweeps several cycles inside the sampling window.
  await call("setParam", ids.lfo, 1, 3);
  // The compressor needs a threshold low enough to work.
  await call("setParam", ids.compressor, 1, -45);
  // Always On (OscillatorProcessor alwaysOnParamId): real audio without MIDI.
  await call("setParam", ids.oscillator, 16, 1);

  await evaluate(`location.reload()`);
  await sleep(1500);
  for (let i = 0; i < 60; i++) {
    try { if ((await evaluate(`document.querySelectorAll('.react-flow__node').length`)) >= kinds.length) break; } catch {}
    await sleep(500);
  }
  await sleep(1000);
  await evaluate(`document.querySelector('.react-flow__controls-fitview')?.click()`);
  await sleep(500);
  // The fit view of this many nodes can sit below the zoom where the overlay
  // stops drawing (LiveOverlay's STILL_BELOW_ZOOM). The slot checks need it
  // drawing; the cutoff itself is checked at the end.
  await evaluate(`window.__loomLiveOverlay?.tune({ stillZoom: 0 })`);

  await call("play");
  await sleep(1500);

  // Everything that moves lives in one slot per visual: sample the debug API.
  const sample = () => evaluate(`(() => {
    const api = window.__loomLiveOverlay;
    if (!api) return null;
    const overlays = api.stats();
    const kinds = {};
    for (const o of overlays) for (const s of o.slots) {
      (kinds[s.kind] ??= []).push({ node: s.node, draws: s.draws, events: s.dataEvents, visible: s.visible, value: s.value ?? null });
    }
    const wires = api.wireStats()[0];
    return {
      kinds,
      frames: overlays.map((o) => o.frames),
      levels: wires ? wires.levels : [],
      time: document.querySelector('.elapsed-time-field')?.textContent ?? null,
      beat: Array.from(document.querySelectorAll('.beat-indicator__dot')).map((d) => d.className + (d.style.boxShadow || '')).join('|'),
    };
  })()`);
  const collect = async () => {
    const out = [];
    for (let i = 0; i < SAMPLES; i++) {
      const s = await sample();
      if (s === null) throw new Error("window.__loomLiveOverlay is missing: the live overlay never mounted");
      out.push(s);
      await sleep(SAMPLE_INTERVAL_MS);
    }
    return out;
  };
  const spanSeconds = ((SAMPLES - 1) * SAMPLE_INTERVAL_MS) / 1000;

  // A slot kind passes when at least one of its slots drew more than once during
  // the window and, if it publishes a value, that value took two or more distinct
  // readings. `needValues` is false for a visual whose debug value is constant.
  const checkKind = (samples, kind, label, { needValues = true, minDraws = 5 } = {}) => {
    const first = samples[0].kinds[kind] ?? [];
    if (first.length === 0) return report(label, false, `no "${kind}" slot registered`);
    let best = { draws: 0, distinct: 0, visible: false };
    for (let i = 0; i < first.length; i++) {
      const series = samples.map((s) => s.kinds[kind]?.[i]);
      if (series.some((x) => x === undefined)) continue;
      const draws = series[series.length - 1].draws - series[0].draws;
      const d = distinct(series.map((x) => x.value));
      const visible = series.every((x) => x.visible);
      if (draws > best.draws || (draws === best.draws && d > best.distinct)) best = { draws, distinct: d, visible };
    }
    const pass = best.visible && best.draws >= minDraws && (!needValues || best.distinct >= 2);
    report(label, pass, `${first.length} slot(s), best: ${best.draws} draws in ${spanSeconds}s, ${best.distinct} distinct values, visible ${best.visible}`);
  };

  const samples = await collect();
  checkKind(samples, "meter.advanced", "Meter node: gauges and footer digits");
  checkKind(samples, "meter.channel", "Mixer strip and output dB meters (fills, hold, LED, digits)");
  checkKind(samples, "compressor.gr", "Compressor gain reduction gauge and digits");
  checkKind(samples, "filter.spectrum", "Filter spectrum bars", { needValues: false });
  checkKind(samples, "playhead.lfoPhases", "LFO playhead");
  checkKind(samples, "playhead.curveLfoPhases", "Custom Curve playhead");
  checkKind(samples, "playhead.pianoRoll", "Piano roll / sequencer playhead column");
  checkKind(samples, "knob.mod", "Knob modulation dot (filter, gain)", { minDraws: 5 });

  // Partial frames clear only a slot's part, so a playhead painted outside it
  // leaves a trail. Read the overlay's real pixels after a few pattern passes.
  await sleep(10000);
  const trail = await evaluate(`(() => {
    const canvas = document.querySelector('canvas.live-overlay');
    const ctx = canvas.getContext('2d');
    const box = canvas.getBoundingClientRect();
    const k = canvas.width / box.width;
    const alphaAt = (x, y) => ctx.getImageData(Math.round((x - box.left) * k), Math.round((y - box.top) * k), 1, 1).data[3];
    const seqNode = document.querySelector('.react-flow__node[data-id="${ids.sequencer}"]');
    let visible = 0, painted = 0;
    for (const col of seqNode.querySelectorAll('.sequencer-node__step-column')) {
      const r = col.getBoundingClientRect();
      const x = r.left + r.width / 2, y = r.bottom - 2;
      if (!document.elementFromPoint(x, y)?.closest('.react-flow__node[data-id="${ids.sequencer}"]')) continue;
      visible++;
      if (alphaAt(x, y) > 0) painted++;
    }
    const roll = document.querySelector('.react-flow__node[data-id="${ids.pianoroll}"]').getBoundingClientRect();
    let outside = 0;
    for (let x = roll.left; x < roll.right; x += 2) if (alphaAt(x, roll.bottom + 4) > 0) outside++;
    return { visible, painted, outside };
  })()`);
  report("Sequencer playhead leaves no trail", trail.visible >= 2 && trail.painted <= 1, `${trail.painted} of ${trail.visible} visible columns painted`);
  report("Piano roll playhead stays inside its node", trail.outside === 0, `${trail.outside} painted samples below the node`);

  // Zoomed out past the cutoff, the overlay clears and stops drawing.
  const overlayState = () => evaluate(`(() => {
    const canvas = document.querySelector('canvas.live-overlay');
    const px = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
    let lit = 0;
    for (let i = 3; i < px.length; i += 4) if (px[i] > 0) lit++;
    const s = window.__loomLiveOverlay.stats()[0];
    return { lit, frames: s.frames, visible: s.slots.filter((x) => x.visible).length };
  })()`);
  await evaluate(`window.__loomLiveOverlay.tune({ stillZoom: 1e9 })`);
  await sleep(300);
  const z0 = await overlayState();
  await sleep(1000);
  const z1 = await overlayState();
  report("Zoomed out: overlay clears and stops drawing", z1.lit === 0 && z1.visible === 0 && z1.frames === z0.frames, `${z1.lit} lit pixels, ${z1.visible} visible slots, ${z1.frames - z0.frames} frames in 1s`);
  await evaluate(`window.__loomLiveOverlay.tune({ stillZoom: 0 })`);

  // The modulated knobs are the only ones with a value; some other knobs register no slot at all.
  const levels = samples.map((s) => s.levels);
  const wireCount = levels[0].length;
  let movingWires = 0;
  for (let w = 0; w < wireCount; w++) if (distinct(levels.map((l) => l[w])) >= 2) movingWires++;
  report("Wire layer: level glow", wireCount > 0 && movingWires >= 1, `${movingWires} of ${wireCount} wires changed level`);

  const time = samples.map((s) => s.time);
  report("Transport time readout (toolbar DOM)", distinct(time) >= 3, `${distinct(time)} distinct readings, last ${time[time.length - 1]}`);
  const beats = samples.map((s) => s.beat);
  report("Beat indicator (toolbar DOM)", distinct(beats) >= 3, `${distinct(beats)} distinct states`);

  // Meter node views: click each tab, wait for its backend data to start flowing,
  // then sample its slot.
  const meterSel = `.react-flow__node[data-id="${ids.meter}"]`;
  const probeView = async (tab, kind, name, opts) => {
    await evaluate(`document.querySelector(${JSON.stringify(meterSel + ' .meter-node__view-tab[title="' + tab + '"]')})?.click()`);
    await sleep(1500);
    checkKind(await collect(), kind, name, opts);
  };
  await probeView("Spectrum", "meter.spectrum", "Meter view: Spectrum");
  await probeView("Scope", "meter.scope", "Meter view: Scope");
  await probeView("Gonio", "meter.goniometer", "Meter view: Goniometer");
  await probeView("Loudness", "meter.loudness", "Meter view: Loudness (history and digits)");
  await probeView("Correlation", "meter.correlation", "Meter view: Correlation (bar and digits)");
  await probeView("Level", "meter.advanced", "Meter view: back to Level");

  // DOM stillness: nothing under .react-flow__nodes may mutate during steady playback.
  const still = await evaluate(`new Promise((r) => {
    const root = document.querySelector('.react-flow__nodes');
    let count = 0; const seen = new Set();
    const mo = new MutationObserver((recs) => { for (const m of recs) { count++; seen.add((m.target.getAttribute?.('class') ?? '#text') + ':' + m.type); } });
    mo.observe(root, { subtree: true, attributes: true, childList: true, characterData: true });
    setTimeout(() => { mo.disconnect(); r({ count, what: Array.from(seen).slice(0, 8) }); }, 2000);
  })`);
  report("DOM stillness: .react-flow__nodes over 2s of playback", still.count === 0, `${still.count} mutations ${still.what.join(", ")}`);

  // The DOM fallback: a docked editor has no overlay, so its playhead is still a DOM write.
  await evaluate(`document.querySelector(${JSON.stringify(`.react-flow__node[data-id="${ids.curveLfo}"] .curve-lfo-node__edit-button`)})?.click()`);
  await sleep(1500);
  const editorX = [];
  for (let i = 0; i < SAMPLES; i++) {
    editorX.push(await evaluate(`document.querySelector('.editor-panel line[opacity="0.7"]')?.getAttribute('x1') ?? null`));
    await sleep(SAMPLE_INTERVAL_MS);
  }
  report("DOM fallback: Custom Curve editor panel playhead", distinct(editorX) >= 3, `${distinct(editorX)} distinct x1 values`);

  // Signal field liveness (window.__loomSignalField, tile-binned shader): while
  // playing it keeps drawing with a non-zero binned segment count, and once
  // stopped and the peak-held emission has decayed it stops drawing altogether.
  const fieldStats = () => evaluate(`window.__loomSignalField?.stats() ?? null`);
  const f0 = await fieldStats();
  await sleep(1000);
  const f1 = await fieldStats();
  if (f0 === null) report("Signal field: draws while playing", false, "window.__loomSignalField is missing");
  else {
    report("Signal field: draws while playing", f1.draws - f0.draws >= 10, `${f1.draws - f0.draws} draws in 1s, idle ${f1.idle}`);
    report("Signal field: tile bins non-empty while playing", f1.lastEntries > 0 && f1.lastNonEmptyTiles > 0, `${f1.lastEntries} entries in ${f1.lastNonEmptyTiles} of ${f1.tiles} tiles, max ${f1.lastMaxPerTile} per tile, overflow ${f1.overflow}`);
  }
  await call("stop");
  // Emission decays with a 0.6s time constant: 1 to 0.001 takes about 4.1s.
  await sleep(6000);
  const f2 = await fieldStats();
  await sleep(1000);
  const f3 = await fieldStats();
  if (f2 !== null && f3 !== null) report("Signal field: no draws after stop once emission decays", f3.draws === f2.draws && f3.idle, `${f3.draws - f2.draws} draws in 1s, idle ${f3.idle}`);
  c.ws.close();
}

try {
  await main();
} catch (e) {
  console.log("HARNESS ERROR:", e.message);
  process.exit(2);
}
const failed = results.filter((r) => !r.pass).length;
console.log(failed === 0 ? "LIVE CHECK PASS" : `LIVE CHECK FAIL (${failed} of ${results.length})`);
process.exit(failed === 0 ? 0 : 1);
