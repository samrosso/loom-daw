// Node client for Loom's Control API. Node 22+, no dependencies.
// Finds the server through the discovery file Loom writes.
import { readFileSync } from "node:fs";
import { join } from "node:path";

export function discoveryFile() {
  if (process.env.LOOM_CONTROL_API_FILE) return process.env.LOOM_CONTROL_API_FILE;
  return join(process.env.APPDATA ?? "", "Loom", "control-api.json");
}

export function discover() {
  if (process.env.LOOM_CONTROL_API_URL) return process.env.LOOM_CONTROL_API_URL;
  const file = discoveryFile();
  let info;
  try {
    info = JSON.parse(readFileSync(file, "utf8"));
  } catch {
    throw new Error(
      `Loom's Control API is not running: no ${file}. ` +
        "Turn it on in Settings > General, or launch with scripts/dev.ps1."
    );
  }
  return info.url;
}

export async function connect({ url = discover(), timeoutMs = 30000 } = {}) {
  const ws = new WebSocket(url);
  await new Promise((resolve, reject) => {
    ws.addEventListener("open", resolve, { once: true });
    ws.addEventListener("error", () => reject(new Error(`Could not connect to ${url.replace(/token=.*/, "token=…")}`)), {
      once: true,
    });
  });

  let nextId = 1;
  const pending = new Map();
  const listeners = new Set();

  ws.addEventListener("message", (m) => {
    const msg = JSON.parse(typeof m.data === "string" ? m.data : m.data.toString());
    if (msg.event !== undefined) {
      for (const fn of listeners) fn(msg.event, msg.data);
      return;
    }
    const p = pending.get(msg.id);
    if (!p) return;
    pending.delete(msg.id);
    clearTimeout(p.timer);
    if (msg.error) p.reject(new Error(msg.error.message));
    else p.resolve(msg.result);
  });

  ws.addEventListener("close", () => {
    for (const p of pending.values()) {
      clearTimeout(p.timer);
      p.reject(new Error("Loom closed the connection"));
    }
    pending.clear();
  });

  // `options.timeoutMs` overrides the connection's, e.g. for song export.
  const call = (method, params = {}, options = {}) =>
    new Promise((resolve, reject) => {
      if (ws.readyState !== WebSocket.OPEN) return reject(new Error("Not connected to Loom"));
      const id = nextId++;
      const limit = options.timeoutMs ?? timeoutMs;
      const timer = setTimeout(() => {
        pending.delete(id);
        reject(new Error(`Loom did not answer ${method} in ${limit} ms`));
      }, limit);
      pending.set(id, { resolve, reject, timer });
      ws.send(JSON.stringify({ id, method, params }));
    });

  return {
    call,
    // Runs one native command, the same one the UI calls.
    command: (name, ...args) => call("call", { name, args }),
    onEvent(fn) {
      listeners.add(fn);
      return () => listeners.delete(fn);
    },
    onClose(fn) {
      ws.addEventListener("close", fn, { once: true });
      return () => ws.removeEventListener("close", fn);
    },
    get open() {
      return ws.readyState === WebSocket.OPEN;
    },
    close: () => ws.close(),
  };
}
