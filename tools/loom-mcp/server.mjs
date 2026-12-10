#!/usr/bin/env node
// MCP server over stdio exposing Loom's Control API as tools.
// No dependencies: MCP is newline-delimited JSON-RPC on stdio.
// Reconnects when Loom restarts, since the token changes.

import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { connect } from "./client.mjs";

const here = dirname(fileURLToPath(import.meta.url));
const BRIDGE_TS = join(here, "..", "..", "ui", "src", "bridge.ts");

let loom = null;
async function client() {
  if (loom?.open) return loom;
  loom = await connect();
  loom.waiting = new Map();
  return loom;
}

// Signatures parsed from ui/src/bridge.ts, the typed half of every command.
let signatureCache = null;
function signatures() {
  if (signatureCache) return signatureCache;
  signatureCache = new Map();
  let source;
  try {
    source = readFileSync(BRIDGE_TS, "utf8");
  } catch {
    return signatureCache;
  }
  const head = /(\/\*\*((?:(?!\*\/)[\s\S])*)\*\/\s*)?export const (\w+) = native</g;
  for (const m of source.matchAll(head)) {
    const generic = splitGeneric(source, m.index + m[0].length);
    if (!generic) continue;
    const name = /^\(\s*"(\w+)"/.exec(source.slice(generic.end + 1))?.[1];
    if (!name) continue;
    const doc = (m[2] ?? "")
      .split("\n")
      .map((l) => l.replace(/^\s*\*\s?/, "").trim())
      .filter(Boolean)
      .join(" ");
    const squash = (t) => t.replace(/\s+/g, " ").trim();
    const args = squash(generic.args).replace(/^\[|\]$/g, "").trim().replace(/,$/, "");
    signatureCache.set(name, `${name}(${args}) => ${squash(generic.returns)}${doc ? ` // ${doc}` : ""}`);
  }
  return signatureCache;
}

// Splits native<Args, Returns> at its top-level comma. Brackets nest; "=>" is no closer.
function splitGeneric(source, from) {
  let depth = 0;
  let comma = -1;
  for (let i = from; i < source.length; i++) {
    const c = source[i];
    if ("[{(<".includes(c)) depth++;
    else if ("]})".includes(c) || (c === ">" && source[i - 1] !== "=")) {
      if (depth === 0) {
        if (c !== ">" || comma < 0) return null;
        return { args: source.slice(from, comma), returns: source.slice(comma + 1, i), end: i };
      }
      depth--;
    } else if (c === "," && depth === 0 && comma < 0) comma = i;
  }
  return null;
}

const text = (value) => ({ content: [{ type: "text", text: typeof value === "string" ? value : JSON.stringify(value, null, 2) }] });

const anyValue = {};
const MAX_NODE_SHOTS = 24;
const briefSchema = { type: "boolean", description: "Keep only top-level scalars of each result, e.g. a new node's id" };
const tools = [
  {
    name: "loom_describe",
    description:
      "Lists every Loom engine command with its typed signature, plus refused ones. Start here. " +
      "Commands are the same native functions the UI calls; run them with loom_call.",
    inputSchema: { type: "object", properties: { query: { type: "string", description: "Filter by name or doc text" } } },
    run: async ({ query }) => {
      const d = await (await client()).call("describe");
      const sigs = signatures();
      const q = (query ?? "").toLowerCase();
      const lines = d.commands
        .map((name) => sigs.get(name) ?? `${name}(...)`)
        .filter((l) => !q || l.toLowerCase().includes(q));
      return text(
        `${lines.join("\n")}\n\nRefused over the API: ${d.blocked.join(", ")}\n` +
          `API methods: ${d.methods.join(", ")}\n\nNotes:\n${(d.notes ?? []).map((n) => `- ${n}`).join("\n")}`
      );
    },
  },
  {
    name: "loom_call",
    description:
      "Runs one Loom engine command by name with positional args, exactly as the UI would. " +
      "Each mutating call is one undo step and the UI updates live. Example: name setParam, args [nodeId, paramId, value]. " +
      "Pass timeoutMs for slow commands such as exportSongToPath; the default is 30000.",
    inputSchema: {
      type: "object",
      properties: {
        name: { type: "string" },
        args: { type: "array", items: anyValue },
        brief: briefSchema,
        timeoutMs: { type: "number", description: "Wait this long for the answer. Default 30000" },
      },
      required: ["name"],
    },
    run: async ({ name, args = [], brief = false, timeoutMs }) =>
      text(await (await client()).call("call", { name, args, brief }, { timeoutMs })),
  },
  {
    name: "loom_transaction",
    description: "Runs several engine commands in order as ONE undo step. Returns each result, brief by default.",
    inputSchema: {
      type: "object",
      properties: {
        calls: {
          type: "array",
          items: {
            type: "object",
            properties: { name: { type: "string" }, args: { type: "array", items: anyValue } },
            required: ["name"],
          },
        },
        brief: { ...briefSchema, default: true },
        timeoutMs: { type: "number", description: "Wait this long for all results. Default 30000" },
      },
      required: ["calls"],
    },
    run: async ({ calls, brief = true, timeoutMs }) =>
      text(await (await client()).call("transaction", { calls, brief }, { timeoutMs })),
  },
  {
    name: "loom_state",
    description:
      "Snapshot of the UI state: node list with ids and kinds, selection, open dialogs, dock and panel state, tempo, transport.",
    inputSchema: { type: "object", properties: {} },
    run: async () => text(await (await client()).call("ui.state")),
  },
  {
    name: "loom_ui_list",
    description:
      "Lists controls by stable id. Params are node:<id>/param:<pid> with value and range. " +
      "Visible buttons, tabs, menu items, toggles and inputs are <scope>/<kind>:<label>. Filter to keep it short.",
    inputSchema: {
      type: "object",
      properties: {
        query: { type: "string", description: "Substring of id or label" },
        scope: { type: "string", description: "Id prefix, e.g. node:12 or app-toolbar" },
        kinds: { type: "array", items: { type: "string" }, description: "param, button, toggle, tab, menuitem, option, slider, input, select, link" },
        includeParams: { type: "boolean" },
        limit: { type: "number" },
      },
    },
    run: async (p) => text(await (await client()).call("ui.list", p)),
  },
  {
    name: "loom_ui_get",
    description: "Reads one control by id: value, range, label, position.",
    inputSchema: { type: "object", properties: { id: { type: "string" } }, required: ["id"] },
    run: async (p) => text(await (await client()).call("ui.get", p)),
  },
  {
    name: "loom_ui_set",
    description:
      "Sets a control: a knob or param to a number in its range, a toggle to true or false, an input to text, a select to an option label.",
    inputSchema: { type: "object", properties: { id: { type: "string" }, value: anyValue }, required: ["id", "value"] },
    run: async (p) => text(await (await client()).call("ui.set", p)),
  },
  {
    name: "loom_ui_invoke",
    description:
      "Acts on a control like a user: click (default), doubleClick, contextMenu, hover, focus. Params accept reset.",
    inputSchema: {
      type: "object",
      properties: {
        id: { type: "string" },
        action: { type: "string", enum: ["click", "doubleClick", "contextMenu", "hover", "focus", "reset"] },
      },
      required: ["id"],
    },
    run: async (p) => text(await (await client()).call("ui.invoke", p)),
  },
  {
    name: "loom_ui_inspect",
    description: "Computed styles, classes, text and box of a control id or of up to 20 elements matching a CSS selector.",
    inputSchema: { type: "object", properties: { id: { type: "string" }, selector: { type: "string" } } },
    run: async (p) => text(await (await client()).call("ui.inspect", p)),
  },
  {
    name: "loom_screenshot",
    description:
      "Captures Loom as PNG. With no target, the whole window. " +
      "nodes: ids or kinds. Each node is framed alone at `scale` and cropped tight: sharp, and far fewer tokens " +
      "than a window shot. Prefer it to shooting a canvas full of nodes. The canvas view is restored after. " +
      "selector: crops to the first matching element, such as a dialog or dock tab.",
    inputSchema: {
      type: "object",
      properties: {
        nodes: {
          type: "array",
          items: { type: ["number", "string"] },
          description: `Node ids, or kinds such as "filter" for every node of that kind. At most ${MAX_NODE_SHOTS}.`,
        },
        selector: { type: "string", description: "CSS selector of one element to crop to" },
        scale: { type: "number", description: "Device pixels per CSS pixel for node shots. Default 2." },
        maxWidth: { type: "number", description: "Downscale wider shots. Default 1600." },
      },
    },
    run: async ({ nodes, selector, scale = 2, maxWidth = 1600 }) => {
      const c = await client();
      const content = [];
      const note = (t) => content.push({ type: "text", text: t });
      const shoot = async (label, crop) => {
        const shot = await c.call("screenshot", crop ? { maxWidth, crop } : { maxWidth });
        note(`${label}${shot.width}x${shot.height}`);
        content.push({ type: "image", data: shot.data, mimeType: shot.mimeType });
      };

      if (!nodes?.length && !selector) {
        await shoot("window ");
        return { content };
      }
      if (selector) {
        const f = await c.call("ui.frame", { selector });
        await shoot(`${selector}: `, f.rect);
      }
      if (nodes?.length) {
        const { nodes: all } = await c.call("ui.state");
        const ids = [];
        for (const n of nodes) {
          if (typeof n === "number" || /^\d+$/.test(n)) ids.push(Number(n));
          else {
            const hits = all.filter((x) => x.kind === n);
            if (hits.length === 0) note(`No ${n} node on the canvas.`);
            ids.push(...hits.map((x) => x.id));
          }
        }
        const unique = [...new Set(ids)];
        if (unique.length > MAX_NODE_SHOTS) note(`Shooting the first ${MAX_NODE_SHOTS} of ${unique.length} nodes.`);
        try {
          for (const id of unique.slice(0, MAX_NODE_SHOTS)) {
            const node = all.find((x) => x.id === id);
            const label = `node ${id} ${node?.kind ?? "?"}${node?.name ? ` "${node.name}"` : ""}`;
            try {
              const f = await c.call("ui.frame", { nodeId: id, scale });
              await shoot(`${label} at ${f.scale}x: `, f.rect);
            } catch (err) {
              note(`${label}: ${err.message ?? err}`);
            }
          }
        } finally {
          await c.call("ui.frame", { restore: true }).catch(() => {});
        }
      }
      return { content };
    },
  },
  {
    name: "loom_css",
    description:
      "Injects a live stylesheet under an id, or removes it when css is empty. Lost on reload. " +
      "Use it to try a style before editing ui/src/styles.",
    inputSchema: { type: "object", properties: { id: { type: "string" }, css: { type: "string" } }, required: ["id"] },
    run: async (p) => text(await (await client()).call("ui.css", p)),
  },
  {
    name: "loom_tokens",
    description: "Lists design tokens, the --loom-* custom properties on :root, with live values.",
    inputSchema: { type: "object", properties: { filter: { type: "string" } } },
    run: async (p) => text(await (await client()).call("ui.tokens", p)),
  },
  {
    name: "loom_token",
    description: "Overrides one design token live, e.g. loom-radius to 4px. Empty value restores it.",
    inputSchema: { type: "object", properties: { name: { type: "string" }, value: { type: "string" } }, required: ["name"] },
    run: async (p) => text(await (await client()).call("ui.token", p)),
  },
  {
    name: "loom_proposal",
    description:
      "Shows the user a design proposal: named variants, each a stylesheet and token overrides. " +
      "The user flips between them in Loom and accepts one. Then wait with loom_wait_event on ui-proposal, " +
      "write the accepted variant into the source, and clear the proposal.",
    inputSchema: {
      type: "object",
      properties: {
        action: { type: "string", enum: ["set", "get", "clear"] },
        name: { type: "string" },
        description: { type: "string" },
        variants: {
          type: "array",
          items: {
            type: "object",
            properties: {
              id: { type: "string" },
              label: { type: "string" },
              css: { type: "string" },
              tokens: { type: "object", additionalProperties: { type: "string" } },
            },
            required: ["id", "label"],
          },
        },
      },
      required: ["action"],
    },
    run: async ({ action, ...proposal }) => text(await (await client()).call(`ui.proposal.${action}`, proposal)),
  },
  {
    name: "loom_reload",
    description: "Reloads the Loom page. The project and engine stay as they are; UI-only state resets.",
    inputSchema: { type: "object", properties: {} },
    run: async () => text(await (await client()).call("ui.reload")),
  },
  {
    name: "loom_wait_event",
    description:
      "Waits for the next push event of the given names, e.g. ui-proposal, external-change, transport-state, param-changed.",
    inputSchema: {
      type: "object",
      properties: { events: { type: "array", items: { type: "string" } }, timeoutMs: { type: "number" } },
      required: ["events"],
    },
    run: async ({ events, timeoutMs = 120000 }) => {
      const c = await client();
      // Subscriptions are per connection, so overlapping waits share them.
      const { waiting } = c;
      for (const e of events) waiting.set(e, (waiting.get(e) ?? 0) + 1);
      try {
        await c.call("subscribe", { events });
        const hit = await new Promise((resolve, reject) => {
          const stop = () => {
            clearTimeout(timer);
            off();
            offClose();
          };
          const timer = setTimeout(() => {
            stop();
            reject(new Error(`No ${events.join(" or ")} event within ${timeoutMs} ms`));
          }, timeoutMs);
          const off = c.onEvent((event, data) => {
            if (!events.includes(event)) return;
            stop();
            resolve({ event, data });
          });
          const offClose = c.onClose(() => {
            stop();
            reject(new Error("Loom closed the connection"));
          });
        });
        return text(hit);
      } finally {
        const done = [];
        for (const e of events) {
          const left = (waiting.get(e) ?? 1) - 1;
          if (left > 0) waiting.set(e, left);
          else {
            waiting.delete(e);
            done.push(e);
          }
        }
        if (done.length > 0) await c.call("unsubscribe", { events: done }).catch(() => {});
      }
    },
  },
];

function send(msg) {
  process.stdout.write(`${JSON.stringify(msg)}\n`);
}

async function handle(msg) {
  const { id, method, params } = msg;
  if (id === undefined) return;

  try {
    if (method === "initialize") {
      return send({
        jsonrpc: "2.0",
        id,
        result: {
          protocolVersion: params?.protocolVersion ?? "2025-06-18",
          capabilities: { tools: {} },
          serverInfo: { name: "loom", version: "1.0.0" },
          instructions:
            "Drives the running Loom DAW. Call loom_describe first. Prefer loom_call for engine edits, " +
            "loom_ui_* for UI-only state, loom_screenshot to check visual results. " +
            "To look at nodes, pass loom_screenshot their ids or kinds, not a whole-canvas shot. " +
            "For CSS values, loom_ui_inspect beats pixels.",
        },
      });
    }
    if (method === "ping") return send({ jsonrpc: "2.0", id, result: {} });
    if (method === "tools/list") {
      return send({
        jsonrpc: "2.0",
        id,
        result: { tools: tools.map(({ name, description, inputSchema }) => ({ name, description, inputSchema })) },
      });
    }
    if (method === "tools/call") {
      const tool = tools.find((t) => t.name === params?.name);
      if (!tool) throw new Error(`Unknown tool ${params?.name}`);
      try {
        return send({ jsonrpc: "2.0", id, result: await tool.run(params.arguments ?? {}) });
      } catch (err) {
        return send({ jsonrpc: "2.0", id, result: { ...text(err.message ?? String(err)), isError: true } });
      }
    }
    send({ jsonrpc: "2.0", id, error: { code: -32601, message: `Method not found: ${method}` } });
  } catch (err) {
    send({ jsonrpc: "2.0", id, error: { code: -32603, message: err.message ?? String(err) } });
  }
}

let buffer = "";
process.stdin.setEncoding("utf8");
process.stdin.on("data", (chunk) => {
  buffer += chunk;
  let nl;
  while ((nl = buffer.indexOf("\n")) >= 0) {
    const line = buffer.slice(0, nl).trim();
    buffer = buffer.slice(nl + 1);
    if (!line) continue;
    let msg;
    try {
      msg = JSON.parse(line);
    } catch {
      continue;
    }
    const job = handle(msg).finally(() => inFlight.delete(job));
    inFlight.add(job);
  }
});
const inFlight = new Set();
process.stdin.on("end", async () => {
  await Promise.allSettled([...inFlight]);
  loom?.close();
  process.exit(0);
});
