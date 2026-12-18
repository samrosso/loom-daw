// ui.frame: frames one node or element for a cropped screenshot.
// The caller restores the camera with { restore: true } when done.

import type { Viewport } from "@xyflow/react";
import { canvasCamera } from "@/lib/canvasCamera";
import { soloLiveOverlays } from "@/live/overlay/LiveOverlayReact";
import { notifyVizRescale } from "@/lib/viz/vizRescale";
import { nextFrame } from "./controls";
import { injectCss } from "./design";

const CHROME_STYLE_ID = "__frame";
const HIDE_CHROME = ".react-flow__minimap, .react-flow__controls, .react-flow__panel { visibility: hidden !important; }";
// compositedViewport re-rasters 150 ms after a move. Viz canvases redraw after.
const SETTLE_MS = 300;
// Flow px around a node. Port handles sit half outside.
const NODE_MARGIN = 14;

let savedViewport: Viewport | null = null;

const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));

function deviceRect(el: Element, margin: number) {
  const dpr = window.devicePixelRatio || 1;
  const r = el.getBoundingClientRect();
  const left = Math.max(0, Math.floor((r.left - margin) * dpr));
  const top = Math.max(0, Math.floor((r.top - margin) * dpr));
  const right = Math.min(window.innerWidth * dpr, Math.ceil((r.right + margin) * dpr));
  const bottom = Math.min(window.innerHeight * dpr, Math.ceil((r.bottom + margin) * dpr));
  return { x: left, y: top, width: Math.max(0, right - left), height: Math.max(0, bottom - top) };
}

async function restore() {
  const camera = canvasCamera();
  const restored = savedViewport !== null && camera !== null;
  if (restored) await camera.setViewport(savedViewport as Viewport);
  savedViewport = null;
  injectCss(CHROME_STYLE_ID, null);
  soloLiveOverlays(null);
  return { restored };
}

async function frameNode(nodeId: number, scale: number) {
  const el = document.querySelector(`.react-flow__node[data-id="${nodeId}"]`);
  if (!el) throw new Error(`Node ${nodeId} is not on the visible canvas. It may sit inside a group.`);
  const camera = canvasCamera();
  if (!camera) throw new Error("The canvas is not mounted");

  savedViewport ??= camera.getViewport();
  const hideOthers =
    `.react-flow__node:not([data-id="${nodeId}"]), .react-flow__edges, .react-flow__edgelabel-renderer, .live-wires` +
    " { visibility: hidden !important; }";
  injectCss(CHROME_STYLE_ID, HIDE_CHROME + hideOthers);
  soloLiveOverlays(String(nodeId));
  const dpr = window.devicePixelRatio || 1;
  await camera.fitView({ nodes: [{ id: String(nodeId) }], padding: 0.03, minZoom: 0.05, maxZoom: scale / dpr, duration: 0 });
  notifyVizRescale(0);
  await wait(SETTLE_MS);
  await nextFrame();
  await nextFrame();

  const zoom = camera.getViewport().zoom;
  return { rect: deviceRect(el, NODE_MARGIN * zoom), scale: Math.round(zoom * dpr * 100) / 100 };
}

export async function frame(p: Record<string, unknown>) {
  if (p.restore === true) return restore();
  if (typeof p.nodeId === "number") {
    const scale = typeof p.scale === "number" && p.scale > 0 ? p.scale : 2;
    return frameNode(p.nodeId, scale);
  }
  if (typeof p.selector === "string" && p.selector) {
    const el = document.querySelector(p.selector);
    if (!el) throw new Error(`Nothing matches "${p.selector}"`);
    await nextFrame();
    return { rect: deviceRect(el, 0), scale: Math.round((window.devicePixelRatio || 1) * 100) / 100 };
  }
  throw new Error("Pass nodeId, selector or restore: true");
}
