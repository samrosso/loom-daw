// The page half of the Control API's ui.* methods.
// ControlApiBridge evaluates window.__loomAutomation.receive(request).
// Each request is answered once through automationReply.

import * as bridge from "@/bridge";
import { useGraphStore } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import {
  actOn,
  findDom,
  nextFrame,
  paramControls,
  parseParamId,
  scanDom,
  setNativeValue,
  stripElement,
  type ControlInfo,
  type InvokeAction,
} from "./controls";
import { frame } from "./frame";
import { clearProposal, injectCss, listTokens, proposalState, setProposal, setToken, type Proposal } from "./design";

interface AutomationRequest {
  requestId: number;
  method: string;
  params?: Record<string, unknown>;
}

type Params = Record<string, unknown>;

const str = (p: Params, key: string) => (typeof p[key] === "string" ? (p[key] as string) : "");

async function list(p: Params) {
  const query = str(p, "query").toLowerCase();
  const scope = str(p, "scope");
  const kinds = Array.isArray(p.kinds) ? (p.kinds as string[]) : null;
  const limit = typeof p.limit === "number" ? p.limit : 300;

  const all: ControlInfo[] = [...(p.includeParams === false ? [] : await paramControls()), ...scanDom().map(stripElement)];
  const hits = all.filter(
    (c) =>
      (!scope || c.scope === scope || c.scope.startsWith(`${scope}/`)) &&
      (!kinds || kinds.includes(c.kind)) &&
      (!query || c.id.toLowerCase().includes(query) || c.label.toLowerCase().includes(query))
  );
  return { total: hits.length, truncated: hits.length > limit, controls: hits.slice(0, limit) };
}

async function getControl(id: string): Promise<ControlInfo> {
  const param = parseParamId(id);
  if (param) {
    const hit = (await paramControls()).find((c) => c.id === id);
    if (!hit) throw new Error(`No param "${id}"`);
    return hit;
  }
  return stripElement(findDom(id));
}

async function setParam(nodeId: number, paramId: number, value: unknown) {
  const node = useGraphStore.getState().nodes.find((n) => n.data.id === nodeId);
  const param = node?.data.params.find((q) => q.id === paramId);
  if (!param) throw new Error(`No param ${paramId} on node ${nodeId}`);
  const n = typeof value === "string" && value.trim() !== "" ? Number(value) : value;
  if (typeof n !== "number" || !Number.isFinite(n)) throw new Error("A param value must be a number");
  const v = Math.min(param.rangeEnd, Math.max(param.rangeStart, n));
  await commitParam(nodeId, paramId, v);
}

async function setControl(id: string, value: unknown) {
  const param = parseParamId(id);
  if (param) {
    await setParam(param.nodeId, param.paramId, value);
    return getControl(id);
  }

  const control = findDom(id);
  const el = control.element;
  if (control.kind === "toggle") {
    if (Boolean(control.value) !== Boolean(value)) actOn(el, "click");
  } else if (el instanceof HTMLInputElement || el instanceof HTMLTextAreaElement) {
    setNativeValue(el, String(value));
  } else if (el instanceof HTMLSelectElement) {
    el.value = String(value);
    el.dispatchEvent(new Event("change", { bubbles: true }));
  } else if (control.kind === "select") {
    actOn(el, "click");
    await nextFrame();
    await nextFrame();
    const wanted = String(value).toLowerCase();
    const options = Array.from(document.querySelectorAll<HTMLElement>('[role="option"],[role="menuitemradio"],[role="menuitem"]'));
    const option =
      options.find((o) => (o.textContent ?? "").trim().toLowerCase() === wanted) ??
      options.find((o) => (o.textContent ?? "").trim().toLowerCase().includes(wanted));
    if (!option) {
      document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
      throw new Error(`No option "${value}". Options: ${options.map((o) => (o.textContent ?? "").trim()).join(", ")}`);
    }
    actOn(option, "click");
  } else {
    throw new Error(`"${id}" is a ${control.kind}. Use ui.invoke instead.`);
  }
  await nextFrame();
  return { ok: true };
}

const INVOKE_ACTIONS: (InvokeAction | "reset")[] = ["click", "doubleClick", "contextMenu", "hover", "focus", "reset"];

async function invoke(p: Params) {
  const id = str(p, "id");
  const action = (str(p, "action") || "click") as InvokeAction | "reset";
  if (!INVOKE_ACTIONS.includes(action)) throw new Error(`Unknown action "${action}". Use ${INVOKE_ACTIONS.join(", ")}.`);
  const param = parseParamId(id);
  if (param) {
    if (action !== "reset") throw new Error('A param supports action "reset" only. Use ui.set for values.');
    const node = useGraphStore.getState().nodes.find((n) => n.data.id === param.nodeId);
    const reset = node?.data.params.find((q) => q.id === param.paramId)?.resetValue;
    if (reset === undefined) throw new Error(`No param "${id}"`);
    await setParam(param.nodeId, param.paramId, reset);
    return getControl(id);
  }
  if (action === "reset") throw new Error('Action "reset" is for params only');
  actOn(findDom(id).element, action);
  await nextFrame();
  return { ok: true };
}

const STYLE_KEYS = [
  "display", "position", "width", "height", "color", "background-color", "background-image", "border",
  "border-color", "border-radius", "box-shadow", "padding", "margin", "gap", "font-family", "font-size",
  "font-weight", "line-height", "letter-spacing", "text-transform", "opacity", "z-index",
];

function describeElement(el: Element) {
  const r = el.getBoundingClientRect();
  const style = getComputedStyle(el);
  const styles: Record<string, string> = {};
  for (const k of STYLE_KEYS) styles[k] = style.getPropertyValue(k);
  return {
    tag: el.tagName.toLowerCase(),
    classes: Array.from(el.classList),
    text: (el.textContent ?? "").replace(/\s+/g, " ").trim().slice(0, 120),
    rect: { x: Math.round(r.x), y: Math.round(r.y), width: Math.round(r.width), height: Math.round(r.height) },
    styles,
  };
}

function inspect(p: Params) {
  const selector = str(p, "selector");
  if (selector) {
    const all = Array.from(document.querySelectorAll(selector));
    return { total: all.length, elements: all.slice(0, 20).map(describeElement) };
  }
  const id = str(p, "id");
  const param = parseParamId(id);
  if (param)
    throw new Error(`A param has no element of its own. Try selector ".react-flow__node[data-id='${param.nodeId}']".`);
  return { total: 1, elements: [describeElement(findDom(id).element)] };
}

// Store fields worth reporting: primitives and small plain values.
function storeState() {
  const s = useGraphStore.getState() as unknown as Record<string, unknown>;
  const out: Record<string, unknown> = {};
  for (const [key, value] of Object.entries(s)) {
    if (typeof value === "function" || key === "nodes" || key === "edges") continue;
    const json = JSON.stringify(value);
    if (json !== undefined && json.length <= 2000) out[key] = value;
  }
  const graph = useGraphStore.getState();
  out.nodes = graph.nodes.map((n) => ({
    id: n.data.id,
    kind: n.data.kind,
    name: n.data.name ?? n.data.pluginName ?? null,
    parentGroupId: n.data.parentGroupId,
    selected: n.selected === true,
    position: { x: Math.round(n.position.x), y: Math.round(n.position.y) },
    // Undefined until React Flow has measured the node.
    width: n.measured?.width,
    height: n.measured?.height,
  }));
  out.edgeCount = graph.edges.length;
  out.openDialogs = Array.from(document.querySelectorAll('[role="dialog"]')).map(
    (d) => d.getAttribute("aria-label") ?? d.querySelector("h1,h2,h3")?.textContent ?? "untitled"
  );
  out.viewport = { width: window.innerWidth, height: window.innerHeight, devicePixelRatio: window.devicePixelRatio };
  return out;
}

async function dispatch(method: string, p: Params): Promise<unknown> {
  switch (method) {
    case "ui.list":
      return list(p);
    case "ui.get":
      return getControl(str(p, "id"));
    case "ui.set":
      return setControl(str(p, "id"), p.value);
    case "ui.invoke":
      return invoke(p);
    case "ui.state":
      return storeState();
    case "ui.settle":
      // Fresh engine state, then React commits and a frame paints.
      await Promise.all([useGraphStore.getState().refresh(), useGraphStore.getState().fetchArrangement()]);
      await nextFrame();
      await nextFrame();
      return { settled: true };
    case "ui.inspect":
      return inspect(p);
    case "ui.frame":
      return frame(p);
    case "ui.css":
      return { injected: injectCss(str(p, "id"), p.css as string | null | undefined) };
    case "ui.token":
      return { name: str(p, "name"), value: setToken(str(p, "name"), p.value as string | null | undefined) };
    case "ui.tokens":
      return listTokens(str(p, "filter") || undefined);
    case "ui.proposal.set":
      setProposal(p as unknown as Proposal);
      return proposalState();
    case "ui.proposal.get":
      return proposalState();
    case "ui.proposal.clear":
      clearProposal();
      return proposalState();
    case "ui.reload":
      // After the reply, so the caller gets its answer.
      setTimeout(() => window.location.reload(), 50);
      return { reloading: true };
    default:
      throw new Error(`Unknown UI method: ${method}`);
  }
}

async function receive(request: AutomationRequest) {
  try {
    const value = await dispatch(request.method, request.params ?? {});
    await bridge.automationReply(request.requestId, { ok: true, value: value ?? null });
  } catch (err) {
    await bridge.automationReply(request.requestId, {
      ok: false,
      error: err instanceof Error ? err.message : String(err),
    });
  }
}

declare global {
  interface Window {
    __loomAutomation?: { receive: (request: AutomationRequest) => void };
  }
}

export function installAutomation() {
  if (!bridge.isNativeHost()) return;
  window.__loomAutomation = { receive: (request) => void receive(request) };
}

// Hot reload re-runs this module. Swap in the new dispatcher.
if (import.meta.hot) {
  import.meta.hot.accept();
  if (window.__loomAutomation) installAutomation();
}
