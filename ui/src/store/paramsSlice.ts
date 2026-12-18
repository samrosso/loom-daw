// Params, Control targets, Group exposure and modulation amounts.

import * as bridge from "@/bridge";
import { nodePatchState } from "./flow";
import { flushPreviews, queuePreview } from "./previewCoalescer";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface ParamsSlice {
  setParamValue: (nodeId: number, paramId: number, value: number) => Promise<void>;
  // Per drag tick: optimistic, preview only.
  setParamValueLive: (nodeId: number, paramId: number, value: number) => void;
  // Patched without previewParam, which would arm too early.
  armRecordAtNextBar: (nodeId: number, paramId: number) => Promise<void>;
  // Same, for Mute.
  setMuteAtNextBar: (nodeId: number, paramId: number, muted: boolean) => Promise<void>;
  mapParameter: (nodeId: number, paramId: number, exposed: boolean) => Promise<void>;

  // Adds or removes a param's Control input port.
  setControlTarget: (nodeId: number, paramId: number, enabled: boolean) => Promise<void>;

  // Mirrors a member's param on its Group.
  exposeGroupParam: (nodeId: number, paramId: number, enabled: boolean) => Promise<void>;

  // Undoable commit of a Control edge's depth.
  setEdgeAmount: (edgeId: number, amount: number) => Promise<void>;
  // Drag-tick preview.
  setEdgeAmountLive: (edgeId: number, amount: number) => void;
  // Undoable polarity toggle.
  setEdgeUnipolar: (edgeId: number, unipolar: boolean) => Promise<void>;
}

// Disarming these merges the take into notes.
// setParam returns no descriptor, so refetch the node.
export const TAKE_ARM_KINDS: ReadonlySet<string> = new Set(["pianoroll", "midiRecorder"]);
export const TAKE_ARM_PARAM_ID = 1;

export const createParamsSlice = (set: StoreSet, get: StoreGet): ParamsSlice => ({
  setParamValue: async (nodeId, paramId, value) => {
    flushPreviews();
    await bridge.setParam(nodeId, paramId, value);
    const kind = get().nodes.find((n) => Number(n.id) === nodeId)?.data.kind;
    if (paramId === TAKE_ARM_PARAM_ID && value < 0.5 && kind !== undefined && TAKE_ARM_KINDS.has(kind)) {
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) {
        set((s) => nodePatchState(patch, s.nodes, s.edges));
        return;
      }
    }
    // Already patched on drag ticks.
    await get().syncState();
  },

  setParamValueLive: (nodeId, paramId, value) => {
    set((s) => {
      const sourceNode = s.nodes.find((n) => Number(n.id) === nodeId);
      const sourceParam = sourceNode?.data.params.find((p) => p.id === paramId);

      // Patch the mirrored or source node too, mid-drag.
      let otherNodeId: number | undefined;
      let otherParamId: number | undefined;
      if (sourceParam?.groupExposedFromNode !== undefined) {
        otherNodeId = sourceParam.groupExposedFromNode;
        otherParamId = sourceParam.groupExposedFromParam;
      } else if (sourceParam?.exposedToGroup && sourceNode) {
        const groupNode = s.nodes.find((n) => Number(n.id) === sourceNode.data.parentGroupId);
        const mirror = groupNode?.data.params.find(
          (p) => p.groupExposedFromNode === nodeId && p.groupExposedFromParam === paramId
        );
        if (groupNode && mirror) {
          otherNodeId = Number(groupNode.id);
          otherParamId = mirror.id;
        }
      }

      return {
        nodes: s.nodes.map((n) => {
          const nId = Number(n.id);
          if (nId === nodeId)
            return { ...n, data: { ...n.data, params: n.data.params.map((p) => (p.id === paramId ? { ...p, value } : p)) } };
          if (otherNodeId !== undefined && nId === otherNodeId)
            return { ...n, data: { ...n.data, params: n.data.params.map((p) => (p.id === otherParamId ? { ...p, value } : p)) } };
          return n;
        }),
      };
    });
    queuePreview(`p${nodeId}:${paramId}`, () => void bridge.previewParam(nodeId, paramId, value));
  },

  armRecordAtNextBar: async (nodeId, paramId) => {
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) === nodeId
          ? { ...n, data: { ...n.data, params: n.data.params.map((p) => (p.id === paramId ? { ...p, value: 1 } : p)) } }
          : n
      ),
    }));
    await bridge.armRecordAtNextBar(nodeId, paramId);
    await get().syncState();
  },

  setMuteAtNextBar: async (nodeId, paramId, muted) => {
    const value = muted ? 1 : 0;
    set((s) => ({
      nodes: s.nodes.map((n) =>
        Number(n.id) === nodeId
          ? { ...n, data: { ...n.data, params: n.data.params.map((p) => (p.id === paramId ? { ...p, value } : p)) } }
          : n
      ),
    }));
    await bridge.setMuteAtNextBar(nodeId, paramId, muted);
    await get().syncState();
  },

  // NodePatch: only `exposed` changes.
  mapParameter: async (nodeId, paramId, exposed) => {
    const patch = await bridge.mapParameter(nodeId, paramId, exposed);
    if (!patch) {
      await get().syncState();
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  // NodePatch: port, mapping and dropped wires.
  setControlTarget: async (nodeId, paramId, enabled) => {
    const patch = await bridge.setControlTarget(nodeId, paramId, enabled);
    if (!patch) {
      set({
        lastError: enabled
          ? "Couldn't make this a modulation target — it may be a stepped param or already mapped."
          : "Couldn't remove this modulation target.",
      });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  exposeGroupParam: async (nodeId, paramId, enabled) => {
    // Patch covers the member and Group mirror.
    const patch = await bridge.setGroupParamExposed(nodeId, paramId, enabled);
    if (!patch) {
      set({
        lastError: enabled
          ? "Couldn't expose this param — the node may not be inside a group."
          : "Couldn't remove this param from the Group's box.",
      });
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
    // A removed mirror can drop an automation lane.
    if (!enabled) void get().fetchArrangement();
  },

  setEdgeAmount: async (edgeId, amount) => {
    flushPreviews();
    await bridge.setEdgeAmount(edgeId, amount);
    // Already patched by setEdgeAmountLive.
    await get().syncState();
  },

  setEdgeAmountLive: (edgeId, amount) => {
    set((s) => ({
      edges: s.edges.map((e) => (e.id !== String(edgeId) ? e : { ...e, data: { ...e.data!, amount } })),
    }));
    queuePreview(`e${edgeId}`, () => void bridge.previewEdgeAmount(edgeId, amount));
  },

  setEdgeUnipolar: async (edgeId, unipolar) => {
    await bridge.setEdgeUnipolar(edgeId, unipolar);
    await get().syncState();
    set((s) => ({
      edges: s.edges.map((e) => (e.id !== String(edgeId) ? e : { ...e, data: { ...e.data!, unipolar } })),
    }));
  },
});
