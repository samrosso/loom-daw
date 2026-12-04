/**
 * Visual regression director, mounted only with ?shot=1 (LOOM_SHOT=1, see
 * MainComponent.cpp). Steps through every palette node kind, every node
 * editor, the dock tabs and every dialog, and logs one cue per scene:
 *
 *   SHOT <name> <x> <y> <w> <h>     device pixels, relative to the page
 *
 * scripts/shots.ps1 tails loom.log, captures the window on each cue and
 * crops to the rect. Each scene holds still for HOLD_MS after its cue.
 */
import { useEffect } from "react";
import * as bridge from "@/bridge";
import { useGraphStore, type DockTab, type EditorPanelKind } from "@/store";
import { PALETTE_KINDS } from "@/types";
import { confirmDialog } from "@/ConfirmDialog";
import { openFreezeDialog } from "@/FreezeDialog";
import { liveStore, type MeterNodeLiveState } from "@/live/liveStore";
import { METER_VIEWS } from "@/nodes/meter/MeterViewTabs";

const HOLD_MS = 1000;
const SETTLE_MS = 1200;
const EDITOR_KINDS: EditorPanelKind[] = ["pianoroll", "sequencer", "audioLoop", "curveLfo", "oscillator", "saturation"];
const DOCK_TABS: Exclude<DockTab, "editor">[] = ["arrangement", "overview", "midi"];

const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));
const store = () => useGraphStore.getState();

async function cue(name: string, el?: Element | null) {
  const dpr = window.devicePixelRatio;
  const r = el?.getBoundingClientRect() ?? new DOMRect(0, 0, window.innerWidth, window.innerHeight);
  const n = (v: number) => Math.round(v * dpr);
  await bridge.logMessage(`SHOT ${name} ${n(r.left)} ${n(r.top)} ${n(r.width)} ${n(r.height)}`);
  await wait(HOLD_MS);
}

function key(k: string, ctrl = false) {
  window.dispatchEvent(new KeyboardEvent("keydown", { key: k, ctrlKey: ctrl, bubbles: true }));
}

function escape() {
  document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
}

const dialog = () => document.querySelector(".panel-dialog__content, [role=dialog]");

// Synthetic Meter readings at time t (seconds): a moving stereo level, a
// pink-ish spectrum, a two-tone scope trace and a fairly wide goniometer
// cloud. The shot run has no reliable audio, and a fixed input makes the
// before and after shots comparable.
function fakeMeterState(t: number, midSide = false): MeterNodeLiveState {
  const wobble = Math.sin(t * 2.1);
  const peak = 0.45 + 0.15 * wobble;
  const bands = Array.from({ length: 96 }, (_, i) => {
    const f = 20 * Math.pow(1000, i / 95);
    const db = -22 - 4 * Math.log2(Math.max(1, f / 120)) + 3 * Math.sin(i * 0.45 + t * 3) - (f < 40 ? 12 : 0);
    return Math.max(0, Math.min(1, (db + 100) / 100));
  });
  const n = 128;
  const scopeMin: number[] = [];
  const scopeMax: number[] = [];
  for (let k = 0; k < n; k++) {
    const x = k / n;
    const v = 0.55 * Math.sin(2 * Math.PI * 3 * x + t * 2) + 0.15 * Math.sin(2 * Math.PI * 11 * x + t);
    scopeMin.push(v - 0.06);
    scopeMax.push(v + 0.06);
  }
  const gonioX: number[] = [];
  const gonioY: number[] = [];
  for (let k = 0; k < 192; k++) {
    const a = k * 0.37 + t * 5;
    const l = 0.5 * Math.sin(a) + 0.12 * Math.sin(a * 7.3);
    const r = 0.4 * Math.sin(a + 0.5) + 0.12 * Math.cos(a * 5.1);
    gonioX.push((l - r) / Math.SQRT2);
    gonioY.push((l + r) / Math.SQRT2);
  }
  return {
    peakLeft: peak,
    peakRight: peak * 0.9,
    rmsLeft: peak * 0.35,
    rmsRight: peak * 0.32,
    truePeakLeft: peak * 1.04,
    truePeakRight: peak * 0.93,
    truePeakMax: 0.62,
    levelLeft: peak * 0.92,
    levelRight: peak * 0.84,
    clipCount: 0,
    lufsMomentary: -14 + 2.5 * wobble,
    lufsShortTerm: -14.5 + 1.2 * Math.sin(t * 0.7),
    lufsIntegrated: -14.2,
    loudnessRange: 4.6,
    correlation: 0.55 + 0.2 * Math.sin(t * 1.3),
    width: 0.35,
    bands,
    bandsSide: midSide ? bands.map((v, i) => Math.max(0, v - 0.18 - 0.05 * Math.sin(i * 0.2))) : undefined,
    scopeMin,
    scopeMax,
    gonioX,
    gonioY,
  };
}

async function feedMeter(nodeId: number, ms: number, midSide = false) {
  const end = performance.now() + ms;
  while (performance.now() < end) {
    const t = performance.now() / 1000;
    liveStore.publish("meterNodeState", { ...liveStore.getChannel("meterNodeState"), [nodeId]: fakeMeterState(t, midSide) });
    await wait(33);
  }
}

const METER_VIEW_PARAM = 603;

// One shot per Meter view, at the node's default size, fed synthetic data.
async function runMeterScenes() {
  const id = (await bridge.addNode("meter", 0, -2400, 0)).newNodeId;
  await store().refresh();
  window.dispatchEvent(new CustomEvent("loom:fit-view", { detail: { nodes: [{ id: String(id) }], maxZoom: 1.5, minZoom: 0.4, padding: 0.2 } }));
  await wait(SETTLE_MS);
  const el = () => document.querySelector(`.react-flow__node[data-id="${id}"]`);
  for (const [i, view] of METER_VIEWS.entries()) {
    store().setParamValueLive(id, METER_VIEW_PARAM, i);
    await store().setParamValue(id, METER_VIEW_PARAM, i);
    await feedMeter(id, 3000);
    const feeding = feedMeter(id, HOLD_MS + 600);
    await cue(`meter-${view.toLowerCase()}`, el());
    await feeding;
  }
  // The Spectrum view's Sono shape, the old Spectrogram view.
  const SHAPE_PARAM = 613;
  const spectrum = METER_VIEWS.indexOf("Spectrum");
  store().setParamValueLive(id, METER_VIEW_PARAM, spectrum);
  await store().setParamValue(id, METER_VIEW_PARAM, spectrum);
  store().setParamValueLive(id, SHAPE_PARAM, 2);
  await store().setParamValue(id, SHAPE_PARAM, 2);
  await feedMeter(id, 4000);
  const feeding = feedMeter(id, HOLD_MS + 600);
  await cue("meter-spectrum-sono", el());
  await feeding;
  // Mid/Side: two curves.
  store().setParamValueLive(id, SHAPE_PARAM, 0);
  await store().setParamValue(id, SHAPE_PARAM, 0);
  store().setParamValueLive(id, 615, 1);
  await store().setParamValue(id, 615, 1);
  await feedMeter(id, 2000, true);
  const feedingMs = feedMeter(id, HOLD_MS + 600, true);
  await cue("meter-spectrum-midside", el());
  await feedingMs;
}

// Hovers a menu row by its label, opening its submenu (React's
// onPointerEnter listens for pointerover).
function hoverMenuRow(label: string) {
  const row = Array.from(document.querySelectorAll(".arrangement-menu__row")).find(
    (r) => r.querySelector(":scope > .arrangement-menu__item .arrangement-menu__label")?.textContent === label
  );
  row?.dispatchEvent(new PointerEvent("pointerover", { bubbles: true }));
}

// Odd time signatures: 7/8, then 3/2 at bar 3 and 13/16 at bar 5, on the
// Arrangement panel, the time signature menu and Settings > General.
async function runTimeSignatureScenes() {
  const a = store().arrangement;
  await store().commitArrangement({
    ...a,
    beatsPerBar: 7,
    beatUnit: 8,
    meterRowShown: true,
    snap: 2,
    songEnd: 24,
    meterChanges: [
      { id: 0, bar: 2, numerator: 3, denominator: 2 },
      { id: 0, bar: 4, numerator: 13, denominator: 16 },
    ],
  });
  store().setArrangementZoom(4);   // 48px a beat: every chip clear of the next
  store().showDockTab("arrangement");
  await wait(SETTLE_MS * 2);
  await cue("timesig-arrangement");

  const chip = document.querySelector(".arrangement-meter__chip--base");
  const r = chip?.getBoundingClientRect();
  chip?.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true, button: 0, clientX: r?.left ?? 0, clientY: r?.bottom ?? 0 }));
  await wait(SETTLE_MS);
  hoverMenuRow("Time signature of bar 1");
  await wait(400);
  hoverMenuRow("Other /16");
  await wait(SETTLE_MS);
  await cue("timesig-menu");
  escape();
  document.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true }));
  store().hideDock();
  await wait(SETTLE_MS);

  key(",", true);
  await wait(SETTLE_MS);
  await cue("timesig-settings", dialog());
  escape();
  await wait(SETTLE_MS);
}

async function run() {
  await wait(2500);
  const dpr = window.devicePixelRatio;
  await bridge.logMessage(`SHOT-VIEW ${Math.round(window.innerWidth * dpr)} ${Math.round(window.innerHeight * dpr)}`);
  await bridge.newProject();
  await store().refresh();

  const set = new URLSearchParams(window.location.search).get("shot");
  if (set === "meter" || set === "timesig") {
    await (set === "meter" ? runMeterScenes() : runTimeSignatureScenes());
    await bridge.logMessage("SHOT-DONE");
    return;
  }

  // Every node kind in one grid, then one frame per node at zoom 1.
  const ids: { kind: string; id: number }[] = [];
  for (const [i, kind] of PALETTE_KINDS.entries()) {
    const id = (await bridge.addNode(kind, (i % 8) * 900, Math.floor(i / 8) * 1100, 0)).newNodeId;
    if (id > 0) ids.push({ kind, id });
  }
  await store().refresh();
  await wait(1500);
  // Control heights, so a size rule that never applied shows in the log.
  for (const sel of [".field-input", ".select__trigger", ".chip-button", ".panel-button", ".ghost-button"]) {
    const heights = new Set(
      Array.from(document.querySelectorAll<HTMLElement>(`.react-flow__node ${sel}`)).map((el) => el.offsetHeight)
    );
    await bridge.logMessage(`SHOT-SIZE ${sel} ${[...heights].sort((a, b) => a - b).join(",")}`);
  }
  for (const { kind, id } of ids) {
    window.dispatchEvent(new CustomEvent("loom:fit-view", { detail: { nodes: [{ id: String(id) }], maxZoom: 1, minZoom: 0.4, padding: 0.1 } }));
    await wait(SETTLE_MS);
    await cue(`node-${kind}`, document.querySelector(`.react-flow__node[data-id="${id}"]`));
  }

  await runMeterScenes();

  const idOf = (kind: string) => ids.find((n) => n.kind === kind)?.id ?? 0;
  for (const kind of EDITOR_KINDS) {
    store().openNodeEditor(idOf(kind), kind);
    await wait(SETTLE_MS * 2);
    await cue(`editor-${kind}`);
  }
  store().closeNodeEditor();
  for (const tab of DOCK_TABS) {
    store().showDockTab(tab);
    await wait(SETTLE_MS * 2);
    await cue(`dock-${tab}`);
  }
  store().hideDock();
  await wait(SETTLE_MS);

  key(",", true);
  await wait(SETTLE_MS);
  for (const trigger of Array.from(document.querySelectorAll<HTMLElement>(".settings-dialog__tab-trigger"))) {
    trigger.dispatchEvent(new MouseEvent("mousedown", { bubbles: true, button: 0 }));
    trigger.focus();
    await wait(SETTLE_MS);
    await cue(`settings-${(trigger.textContent ?? "").trim().toLowerCase()}`, dialog());
  }
  escape();
  await wait(SETTLE_MS);

  key("F1");
  await wait(SETTLE_MS);
  await cue("dialog-shortcuts", dialog());
  escape();
  await wait(SETTLE_MS);

  key("e", true);
  await wait(SETTLE_MS);
  await cue("dialog-export", dialog());
  escape();
  await wait(SETTLE_MS);

  void confirmDialog({ title: "Discard changes?", message: "The current project has unsaved changes.", confirmLabel: "Discard", danger: true });
  await wait(SETTLE_MS);
  await cue("dialog-confirm", dialog());
  escape();
  await wait(SETTLE_MS);

  openFreezeDialog(idOf("reverb"));
  await wait(SETTLE_MS);
  await cue("dialog-freeze", dialog());
  escape();
  await wait(SETTLE_MS);

  window.dispatchEvent(new CustomEvent("loom:fit-view", { detail: { padding: 0.05 } }));
  await wait(SETTLE_MS);
  await cue("canvas-all");
  await bridge.logMessage("SHOT-DONE");
}

export function ShotDirector() {
  useEffect(() => {
    run().catch((e) => void bridge.logMessage(`SHOT-DONE error ${String(e)}`));
  }, []);
  return null;
}
