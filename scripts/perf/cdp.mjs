// Minimal CDP helper. Port defaults to 9222.
import { setTimeout as sleep } from "node:timers/promises";

// launch.ps1 sets a per-run port, so agents never cross.
const PORT = process.env.LOOM_CDP_PORT || "9222";

async function target() {
  for (let i = 0; i < 240; i++) {
    try {
      const list = await (await fetch(`http://127.0.0.1:${PORT}/json`)).json();
      const page = list.find((t) => t.type === "page");
      if (page) return page.webSocketDebuggerUrl;
    } catch {}
    await sleep(250);
  }
  throw new Error("no CDP target");
}

// Stale WebView2 may answer /json. Retry until connected.
export async function open() {
  let ws = null;
  for (let i = 0; i < 60 && ws === null; i++) {
    const sock = new WebSocket(await target());
    const ok = await new Promise((r) => {
      sock.addEventListener("open", () => r(true));
      sock.addEventListener("error", () => r(false));
      setTimeout(() => r(false), 1500);
    });
    if (ok) ws = sock;
    else { try { sock.close(); } catch {} await sleep(100); }
  }
  if (ws === null) throw new Error("could not open CDP socket");

  let seq = 0;
  const pending = new Map();
  ws.addEventListener("message", (m) => {
    const msg = JSON.parse(m.data);
    if (msg.id && pending.has(msg.id)) {
      const { res, rej } = pending.get(msg.id);
      pending.delete(msg.id);
      msg.error ? rej(new Error(JSON.stringify(msg.error))) : res(msg.result);
    }
  });
  ws.addEventListener("close", () => {
    for (const { rej } of pending.values()) rej(new Error("CDP socket closed"));
    pending.clear();
  });
  const send = (method, params = {}) =>
    new Promise((res, rej) => {
      const id = ++seq;
      const timer = setTimeout(() => { pending.delete(id); rej(new Error(`CDP timeout: ${method}`)); }, 60000);
      pending.set(id, { res: (v) => { clearTimeout(timer); res(v); }, rej: (e) => { clearTimeout(timer); rej(e); } });
      ws.send(JSON.stringify({ id, method, params }));
    });
  const evaluate = async (expression) => {
    const r = await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
    if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails));
    return r.result.value;
  };
  // Calls native functions with promise ids above the app's.
  const call = (name, ...params) =>
    evaluate(`new Promise((r) => {
      const id = 2e9 + Math.floor(Math.random() * 1e6);
      const tok = window.__JUCE__.backend.addEventListener("__juce__complete", ({promiseId, result}) => {
        if (promiseId === id) { window.__JUCE__.backend.removeEventListener(tok); r(result); }
      });
      window.__JUCE__.backend.emitEvent("__juce__invoke", { name: ${JSON.stringify(name)}, params: ${JSON.stringify(params)}, resultId: id });
    })`);
  return { ws, send, evaluate, call };
}

export async function waitForApp(c) {
  for (let i = 0; i < 60; i++) {
    try {
      if (await c.evaluate(`!!window.__JUCE__ && document.querySelectorAll('.react-flow__node').length > 0`)) return;
    } catch {}
    await sleep(500);
  }
  throw new Error("app never rendered");
}
