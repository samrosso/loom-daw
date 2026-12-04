/**
 * Tunnel In / Tunnel Out: a cable-free link between two points of the graph
 * (see Source/Graph/GraphTypes.h's NodeKind::TunnelIn). One renderer for
 * both kinds, parameterized on data.kind, like GroupIONode.
 *
 * Every tunnel naming the same channel (data.tunnelChannel) is linked.
 * The channel carries one signal kind, the node's single port's own kind:
 * the Tunnel In's Type chips retype the whole channel (cables on the old
 * kind are dropped), a Tunnel Out just follows. Several Ins on one channel
 * are summed.
 *
 * Channel row: the dropdown moves this one tunnel onto another channel
 * (or a fresh one); the pencil renames the channel for every member, so
 * the links survive. Both can be refused by the backend: a move that
 * would close an audio/MIDI loop, a rename onto a name already used.
 *
 * Selecting a tunnel outlines its partners on the canvas.
 */
import { memo, useMemo, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import { chipButtonClass } from "@/lib/buttonStyles";
import type { PortKind } from "@/types";

const KIND_OPTIONS: { kind: PortKind; label: string }[] = [
  { kind: "audio", label: "Audio" },
  { kind: "midi", label: "MIDI" },
  { kind: "control", label: "Mod" },
];

const NEW_CHANNEL = "\u0000new";

function isTunnelKind(kind: string): boolean {
  return kind === "tunnelIn" || kind === "tunnelOut";
}

// The first "Tunnel N" no tunnel uses yet, same rule as the backend's own
// default for a new Tunnel In (ProjectController::addNode).
function freshChannelName(used: readonly string[]): string {
  for (let n = 1; ; ++n) {
    const candidate = `Tunnel ${n}`;
    if (!used.includes(candidate)) return candidate;
  }
}

function TunnelNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const isIn = data.kind === "tunnelIn";
  const port = data.ports[0];
  const kind: PortKind = port?.kind ?? "audio";
  const channel = data.tunnelChannel ?? "";

  const setTunnelChannel = useGraphStore((s) => s.setTunnelChannel);
  const renameTunnelChannel = useGraphStore((s) => s.renameTunnelChannel);
  const setTunnelKind = useGraphStore((s) => s.setTunnelKind);

  // Primitives only, so these selectors stay stable between renders (see
  // conventions.md's "selectors must return a stable reference").
  const channelsKey = useGraphStore((s) => {
    const names = new Set<string>();
    for (const n of s.nodes)
      if (isTunnelKind(n.data.kind) && n.data.tunnelChannel) names.add(n.data.tunnelChannel);
    return [...names].sort((a, b) => a.localeCompare(b)).join("\u0000");
  });
  const partnerCount = useGraphStore((s) =>
    channel === ""
      ? 0
      : s.nodes.filter(
          (n) => n.data.kind === (isIn ? "tunnelOut" : "tunnelIn") && n.data.tunnelChannel === channel
        ).length
  );
  const partnerSelected = useGraphStore((s) =>
    channel === ""
      ? false
      : s.nodes.some(
          (n) => n.selected && n.id !== id && isTunnelKind(n.data.kind) && n.data.tunnelChannel === channel
        )
  );

  const channels = useMemo(() => (channelsKey === "" ? [] : channelsKey.split("\u0000")), [channelsKey]);

  const [renaming, setRenaming] = useState(false);
  const [draft, setDraft] = useState("");
  const [error, setError] = useState<string | null>(null);

  async function moveTo(value: string) {
    const target = value === NEW_CHANNEL ? freshChannelName(channels) : value;
    if (target === channel) return;
    const ok = await setTunnelChannel(nodeId, target);
    setError(ok ? null : "That channel would close an audio or MIDI loop.");
  }

  function startRename() {
    setDraft(channel);
    setRenaming(true);
  }

  async function finishRename(commit: boolean) {
    setRenaming(false);
    const trimmed = draft.trim();
    if (!commit || trimmed === "" || trimmed === channel) return;
    const ok = await renameTunnelChannel(nodeId, trimmed);
    setError(ok ? null : `"${trimmed}" is already used by another channel.`);
  }

  async function changeKind(next: PortKind) {
    if (next === kind) return;
    const ok = await setTunnelKind(nodeId, next);
    setError(ok ? null : "Could not change the type.");
  }

  const options = [
    ...channels.map((c) => ({ value: c, label: c })),
    ...(isIn ? [{ value: NEW_CHANNEL, label: "+ New channel" }] : []),
  ];

  const partnerLabel = isIn
    ? partnerCount === 0
      ? "No Tunnel Out on this channel"
      : `Feeds ${partnerCount} Tunnel Out${partnerCount === 1 ? "" : "s"}`
    : partnerCount === 0
      ? "No Tunnel In on this channel"
      : partnerCount === 1
        ? "Fed by 1 Tunnel In"
        : `Fed by ${partnerCount} Tunnel Ins, summed`;

  const kindLabel = KIND_OPTIONS.find((o) => o.kind === kind)?.label ?? kind;

  return (
    <div
      className={`tunnel-node node-box ${selected ? "node-box--selected" : ""} ${
        partnerSelected && !selected ? "tunnel-node--linked" : ""
      }`}
    >
      <div className="tunnel-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={isIn ? "Tunnel In" : "Tunnel Out"} />
      </div>

      <div className="tunnel-node__ports node-box__ports">
        <div>{isIn && port && <PortRow port={port} id={String(port.id)} />}</div>
        <div>{!isIn && port && <PortRow port={port} id={String(port.id)} />}</div>
      </div>

      <div className="tunnel-node__body node-box__params">
        <div className="tunnel-node__row">
          <span className="tunnel-node__label">Channel</span>
          {renaming ? (
            <input
              autoFocus
              type="text"
              maxLength={64}
              className="nodrag nowheel field-input tunnel-node__rename"
              value={draft}
              onChange={(e) => setDraft(e.target.value)}
              onBlur={() => void finishRename(true)}
              onKeyDown={(e) => {
                e.stopPropagation();
                if (e.key === "Enter") void finishRename(true);
                if (e.key === "Escape") void finishRename(false);
              }}
              onPointerDown={(e) => e.stopPropagation()}
            />
          ) : (
            <>
              <SearchableSelect
                className="tunnel-node__select"
                value={channel}
                options={options}
                onChange={(value) => void moveTo(value)}
                placeholder="No channel"
              />
              <button
                type="button"
                className={chipButtonClass("neutral", "tunnel-node__rename-button")}
                title="Rename this channel everywhere"
                aria-label="Rename channel"
                onClick={startRename}
              >
                <svg viewBox="0 0 16 16" width="11" height="11" aria-hidden fill="none">
                  <path
                    d="M3 13 L3.6 10.4 L10.8 3.2 L12.8 5.2 L5.6 12.4 Z"
                    stroke="currentColor"
                    strokeWidth="1.3"
                    strokeLinejoin="round"
                  />
                </svg>
              </button>
            </>
          )}
        </div>

        {isIn ? (
          <div className="tunnel-node__row">
            <span className="tunnel-node__label">Type</span>
            <div className="tunnel-node__kinds">
              {KIND_OPTIONS.map((o) => (
                <button
                  key={o.kind}
                  type="button"
                  className={chipButtonClass(o.kind === kind ? "selected" : "neutral", "tunnel-node__kind")}
                  title={
                    o.kind === kind
                      ? undefined
                      : `Switch the whole channel to ${o.label}. Cables on the current type are removed.`
                  }
                  onClick={() => void changeKind(o.kind)}
                >
                  {o.label}
                </button>
              ))}
            </div>
          </div>
        ) : (
          <div className="tunnel-node__row">
            <span className="tunnel-node__label">Type</span>
            <span className="tunnel-node__kind-readout">{kindLabel}</span>
          </div>
        )}

        <div className={`tunnel-node__status ${partnerCount === 0 ? "tunnel-node__status--alone" : ""}`}>
          {partnerLabel}
        </div>
        {error && <div className="status-banner status-banner--error status-banner--compact">{error}</div>}
      </div>
    </div>
  );
}

export const TunnelNode = memo(TunnelNodeImpl);
