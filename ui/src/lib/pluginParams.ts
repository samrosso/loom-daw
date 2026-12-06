import { useEffect, useState } from "react";
import * as bridge from "@/bridge";
import type { NodeDescriptor } from "@/types";

export type PluginParamList = readonly (readonly [number, string])[];

const cache = new Map<string, PluginParamList>();
const inFlight = new Map<string, Promise<PluginParamList>>();

function cacheKey(data: Pick<NodeDescriptor, "id" | "pluginIdentifier" | "paramCount">): string {
  return `${data.id}:${data.pluginIdentifier ?? ""}:${data.paramCount ?? 0}`;
}

export function isPluginNode(data: Pick<NodeDescriptor, "paramCount">): boolean {
  return data.paramCount !== undefined;
}

export function fetchPluginParamList(
  data: Pick<NodeDescriptor, "id" | "pluginIdentifier" | "paramCount">
): Promise<PluginParamList> {
  const key = cacheKey(data);
  const hit = cache.get(key);
  if (hit) return Promise.resolve(hit);
  let pending = inFlight.get(key);
  if (!pending) {
    pending = bridge.getPluginParamList(data.id).then((rows) => {
      cache.set(key, rows);
      inFlight.delete(key);
      return rows;
    });
    pending.catch(() => inFlight.delete(key));
    inFlight.set(key, pending);
  }
  return pending;
}

/** Param lists by node id. Fills in as fetches land. */
export function usePluginParamLists(nodes: readonly Pick<NodeDescriptor, "id" | "pluginIdentifier" | "paramCount">[]) {
  const [lists, setLists] = useState<ReadonlyMap<number, PluginParamList>>(new Map());
  const signature = nodes
    .filter((n) => isPluginNode(n) && n.pluginIdentifier)
    .map(cacheKey)
    .join("|");
  useEffect(() => {
    let cancelled = false;
    for (const n of nodes) {
      if (!isPluginNode(n) || !n.pluginIdentifier) continue;
      fetchPluginParamList(n).then(
        (rows) => !cancelled && setLists((prev) => new Map(prev).set(n.id, rows)),
        () => {}
      );
    }
    return () => {
      cancelled = true;
    };
  }, [signature]);
  return lists;
}

/** Full param list of one plugin node, undefined until fetched. */
export function usePluginParamList(
  data: Pick<NodeDescriptor, "id" | "pluginIdentifier" | "paramCount">,
  enabled = true
): PluginParamList | undefined {
  const key = cacheKey(data);
  const [fetched, setFetched] = useState<{ key: string; rows: PluginParamList }>();
  useEffect(() => {
    if (!enabled || !data.pluginIdentifier) return;
    let cancelled = false;
    fetchPluginParamList(data).then(
      (rows) => !cancelled && setFetched({ key, rows }),
      () => {}
    );
    return () => {
      cancelled = true;
    };
  }, [key, enabled]);
  return fetched?.key === key ? fetched.rows : undefined;
}
