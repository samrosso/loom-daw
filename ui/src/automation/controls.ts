// Control API: every knob and clickable element, by stable id.
// Params come from the store. The rest is a DOM scan.
// DOM ids are scope/kind:label, with #n for duplicates.

import { useGraphStore, paramOptions, type LoomNode } from "@/store";
import * as bridge from "@/bridge";
import { LABELS } from "@/Palette";
import type { ParamDescriptor } from "@/types";

export type ControlKind =
  | "param"
  | "button"
  | "toggle"
  | "tab"
  | "menuitem"
  | "option"
  | "slider"
  | "input"
  | "select"
  | "link";

export interface ControlInfo {
  id: string;
  kind: ControlKind;
  label: string;
  scope: string;
  value?: unknown;
  // Modulated or automated value, when it differs from value.
  liveValue?: number;
  min?: number;
  max?: number;
  stepped?: boolean;
  options?: { value: number; label: string }[];
  disabled?: boolean;
  // Scrolled away or outside the window. Acting scrolls it in.
  offscreen?: boolean;
  rect?: { x: number; y: number; width: number; height: number };
}

interface DomControl extends ControlInfo {
  element: HTMLElement;
}

const INTERACTIVE = [
  "button",
  "a[href]",
  "input",
  "select",
  "textarea",
  '[role="button"]',
  '[role="tab"]',
  '[role="menuitem"]',
  '[role="menuitemcheckbox"]',
  '[role="menuitemradio"]',
  '[role="switch"]',
  '[role="checkbox"]',
  '[role="slider"]',
  '[role="option"]',
  '[role="combobox"]',
].join(",");

const PARAM_ID = /^node:(\d+)\/param:(\d+)$/;

function squash(text: string | null | undefined, max = 48): string {
  const t = (text ?? "").replace(/\s+/g, " ").trim();
  return t.length > max ? `${t.slice(0, max - 1)}…` : t;
}

function kindOf(el: HTMLElement): ControlKind {
  const role = el.getAttribute("role");
  if (role === "switch" || role === "checkbox" || role === "menuitemcheckbox") return "toggle";
  if (role === "tab") return "tab";
  if (role === "menuitem" || role === "menuitemradio") return "menuitem";
  if (role === "option") return "option";
  if (role === "slider") return "slider";
  if (role === "combobox" || el.getAttribute("aria-haspopup") === "listbox") return "select";
  if (el instanceof HTMLAnchorElement) return "link";
  if (el instanceof HTMLSelectElement) return "select";
  if (el instanceof HTMLInputElement) {
    if (el.type === "checkbox" || el.type === "radio") return "toggle";
    if (el.type === "range") return "slider";
    if (el.type === "button" || el.type === "submit") return "button";
    return "input";
  }
  if (el instanceof HTMLTextAreaElement) return "input";
  return "button";
}

function labelOf(el: HTMLElement): string {
  const aria = el.getAttribute("aria-label");
  if (aria) return squash(aria);
  const labelledBy = el.getAttribute("aria-labelledby");
  if (labelledBy) {
    const text = labelledBy
      .split(/\s+/)
      .map((id) => document.getElementById(id)?.textContent ?? "")
      .join(" ");
    if (squash(text)) return squash(text);
  }
  if (el.title) return squash(el.title);
  const own = squash(el.innerText);
  if (own) return own;
  const forLabel = el.id ? document.querySelector<HTMLLabelElement>(`label[for="${CSS.escape(el.id)}"]`) : null;
  const label = forLabel ?? el.closest("label");
  if (label && squash(label.innerText)) return squash(label.innerText);
  if (el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement) {
    if (el.placeholder) return squash(el.placeholder);
    if (el.name) return squash(el.name);
  }
  return "";
}

// The first class token of a top-level region, e.g. "palette-dock".
function regionOf(el: HTMLElement): string {
  let node: HTMLElement | null = el;
  while (node && node.parentElement) {
    const parent: HTMLElement = node.parentElement;
    if (parent.classList.contains("app-root") || parent.classList.contains("app-root__body") ||
        parent.classList.contains("app-root__main") || parent === document.body) {
      return node.classList[0] ?? node.tagName.toLowerCase();
    }
    node = parent;
  }
  return "page";
}

function scopeOf(el: HTMLElement): string {
  const parts: string[] = [];
  let node: HTMLElement | null = el.parentElement;
  while (node && node !== document.body) {
    const explicit = node.getAttribute("data-loom-id");
    if (explicit) {
      parts.unshift(explicit);
    } else if (node.classList.contains("react-flow__node") && node.dataset.id) {
      parts.unshift(`node:${node.dataset.id}`);
      break;
    } else if (node.getAttribute("role") === "dialog") {
      const title = node.querySelector("h1,h2,h3,[data-dialog-title]")?.textContent;
      parts.unshift(`dialog:${squash(node.getAttribute("aria-label") ?? title, 32) || "untitled"}`);
      break;
    } else if (node.getAttribute("role") === "menu" || node.getAttribute("role") === "listbox") {
      parts.unshift(node.getAttribute("role")!);
      break;
    }
    node = node.parentElement;
  }
  if (parts.length === 0 || (!parts[0].startsWith("node:") && !parts[0].startsWith("dialog:") &&
      parts[0] !== "menu" && parts[0] !== "listbox")) {
    parts.unshift(regionOf(el));
  }
  return parts.join("/");
}

function isRendered(el: HTMLElement): boolean {
  const r = el.getBoundingClientRect();
  if (r.width <= 0 || r.height <= 0) return false;
  const style = getComputedStyle(el);
  return style.visibility !== "hidden" && style.display !== "none";
}

// Outside the window or clipped by a scrolling ancestor.
function isOffscreen(el: HTMLElement): boolean {
  const r = el.getBoundingClientRect();
  if (r.bottom < 0 || r.right < 0 || r.top > window.innerHeight || r.left > window.innerWidth) return true;
  for (let p = el.parentElement; p && p !== document.body; p = p.parentElement) {
    const s = getComputedStyle(p);
    if (s.overflowX === "visible" && s.overflowY === "visible") continue;
    const c = p.getBoundingClientRect();
    if (r.bottom <= c.top || r.top >= c.bottom || r.right <= c.left || r.left >= c.right) return true;
  }
  return false;
}

function domValue(el: HTMLElement): unknown {
  if (el instanceof HTMLInputElement) {
    if (el.type === "checkbox" || el.type === "radio") return el.checked;
    if (el.type === "range" || el.type === "number") return Number(el.value);
    return el.value;
  }
  if (el instanceof HTMLTextAreaElement || el instanceof HTMLSelectElement) return el.value;
  const checked = el.getAttribute("aria-checked") ?? el.getAttribute("aria-pressed");
  if (checked !== null) return checked === "true";
  const selected = el.getAttribute("aria-selected");
  if (selected !== null) return selected === "true";
  const now = el.getAttribute("aria-valuenow");
  if (now !== null) return Number(now);
  if (kindOf(el) === "select") return squash(el.textContent);
  return undefined;
}

export function scanDom(): DomControl[] {
  const seen = new Map<string, number>();
  const out: DomControl[] = [];
  for (const el of Array.from(document.querySelectorAll<HTMLElement>(INTERACTIVE))) {
    if (el.closest("[data-loom-automation-ignore]") || !isRendered(el)) continue;
    const kind = kindOf(el);
    const label = labelOf(el) || `${el.tagName.toLowerCase()}`;
    const scope = scopeOf(el);
    const base = `${scope}/${kind}:${label}`;
    const n = (seen.get(base) ?? 0) + 1;
    seen.set(base, n);
    const r = el.getBoundingClientRect();
    out.push({
      id: n === 1 ? base : `${base}#${n}`,
      kind,
      label,
      scope,
      value: domValue(el),
      disabled: (el as HTMLButtonElement).disabled === true || el.getAttribute("aria-disabled") === "true",
      offscreen: isOffscreen(el),
      rect: { x: Math.round(r.x), y: Math.round(r.y), width: Math.round(r.width), height: Math.round(r.height) },
      element: el,
    });
  }
  return out;
}

const TOGGLE_LABELS = ["Off", "On"];

function optionLabels(nodes: LoomNode[], nodeId: number, p: ParamDescriptor): readonly string[] | undefined {
  if (!p.stepped) return undefined;
  return paramOptions(nodes, nodeId, p.id) ?? (p.rangeEnd - p.rangeStart === 1 ? TOGGLE_LABELS : undefined);
}

// Hz and synced rates share one name and row.
// The synced twin is always declared second.
function paramLabel(params: ParamDescriptor[], p: ParamDescriptor): string {
  const first = params.find((q) => q.name === p.name);
  const syncTwin = first !== p && params.some((q) => q.name === "Sync");
  return syncTwin ? `${p.name} Sync` : p.name;
}

async function fetchModulated(): Promise<Record<string, number>> {
  const out: Record<string, number> = {};
  for (const [node, param, value] of await bridge.getModulatedValues()) out[`${node}:${param}`] = value;
  return out;
}

export async function paramControls(): Promise<ControlInfo[]> {
  const modulated = await fetchModulated();
  const out: ControlInfo[] = [];
  const nodes = useGraphStore.getState().nodes;
  for (const n of nodes) {
    const nodeName = n.data.name || n.data.pluginName || (LABELS as Record<string, string>)[n.data.kind] || n.data.kind;
    for (const p of n.data.params) {
      const live = modulated[`${n.data.id}:${p.id}`];
      const labels = optionLabels(nodes, n.data.id, p);
      out.push({
        id: `node:${n.data.id}/param:${p.id}`,
        kind: "param",
        label: `${nodeName} / ${paramLabel(n.data.params, p)}`,
        scope: `node:${n.data.id}`,
        value: p.value,
        ...(live !== undefined && live !== p.value ? { liveValue: live } : {}),
        min: p.rangeStart,
        max: p.rangeEnd,
        stepped: p.stepped,
        ...(labels ? { options: labels.map((label, i) => ({ value: p.rangeStart + i, label })) } : {}),
      });
    }
  }
  return out;
}

export function parseParamId(id: string): { nodeId: number; paramId: number } | null {
  const m = PARAM_ID.exec(id);
  return m ? { nodeId: Number(m[1]), paramId: Number(m[2]) } : null;
}

export function findDom(id: string): DomControl {
  const controls = scanDom();
  const hit = controls.find((c) => c.id === id);
  if (hit) return hit;
  const words = id.toLowerCase().split(/[/:#\s]+/).filter((w) => w.length > 2);
  const near = controls
    .filter((c) => words.some((w) => c.id.toLowerCase().includes(w)))
    .slice(0, 5)
    .map((c) => c.id);
  throw new Error(`No control "${id}".${near.length ? ` Close matches: ${near.join(", ")}` : ""}`);
}

export function stripElement(c: DomControl): ControlInfo {
  const { element, ...info } = c;
  void element;
  return info;
}

export type InvokeAction = "click" | "doubleClick" | "contextMenu" | "hover" | "focus";

export function actOn(el: HTMLElement, action: InvokeAction) {
  if (isOffscreen(el)) el.scrollIntoView({ block: "nearest", inline: "nearest" });
  const r = el.getBoundingClientRect();
  const at = { bubbles: true, cancelable: true, composed: true, clientX: r.x + r.width / 2, clientY: r.y + r.height / 2 };
  const pointer = { ...at, pointerId: 1, pointerType: "mouse", isPrimary: true };

  if (action === "focus") {
    el.focus();
    return;
  }
  if (action === "hover") {
    el.dispatchEvent(new PointerEvent("pointerover", pointer));
    el.dispatchEvent(new PointerEvent("pointerenter", { ...pointer, bubbles: false }));
    el.dispatchEvent(new MouseEvent("mouseover", at));
    el.dispatchEvent(new PointerEvent("pointermove", pointer));
    return;
  }
  if (action === "contextMenu") {
    el.dispatchEvent(new PointerEvent("pointerdown", { ...pointer, button: 2, buttons: 2 }));
    el.dispatchEvent(new MouseEvent("contextmenu", { ...at, button: 2, buttons: 2 }));
    el.dispatchEvent(new PointerEvent("pointerup", { ...pointer, button: 2 }));
    return;
  }

  const clicks = action === "doubleClick" ? 2 : 1;
  for (let i = 1; i <= clicks; i++) {
    el.dispatchEvent(new PointerEvent("pointerdown", { ...pointer, button: 0, buttons: 1 }));
    el.dispatchEvent(new MouseEvent("mousedown", { ...at, button: 0, buttons: 1, detail: i }));
    el.focus?.();
    el.dispatchEvent(new PointerEvent("pointerup", { ...pointer, button: 0 }));
    el.dispatchEvent(new MouseEvent("mouseup", { ...at, button: 0, detail: i }));
    el.dispatchEvent(new MouseEvent("click", { ...at, button: 0, detail: i }));
  }
  if (clicks === 2) el.dispatchEvent(new MouseEvent("dblclick", { ...at, button: 0, detail: 2 }));
}

// React tracks input values. The prototype setter bypasses its cache.
export function setNativeValue(el: HTMLInputElement | HTMLTextAreaElement, value: string) {
  const proto = el instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
  Object.getOwnPropertyDescriptor(proto, "value")?.set?.call(el, value);
  el.dispatchEvent(new Event("input", { bubbles: true }));
  el.dispatchEvent(new Event("change", { bubbles: true }));
}

export const nextFrame = () => new Promise<void>((r) => requestAnimationFrame(() => r()));
