// Parameter edits, Control targets, Group exposure and modulation edge
// amounts.

import * as bridge from "@/bridge";
import { nodePatchState } from "./flow";
import type { StoreSet, StoreGet } from "./storeTypes";

export interface ParamsSlice {
  setParamValue: (nodeId: number, paramId: number, value: number) => Promise<void>;
  // M10 polish: fires on every pointer-move tick of a knob drag — patches
  // the store optimistically (same shape as the onParamChanged push-event
  // handler below) and fires bridge.previewParam without a full refresh(),
  // so dragging a knob doesn't cost a getGraphState() round trip per pixel.
  // setParamValue (above) is still what runs once on release.
  setParamValueLive: (nodeId: number, paramId: number, value: number) => void;
  // Ctrl+click on a record-arm button: arms it with its next take starting
  // on the next bar line (bridge.armRecordAtNextBar). The param is patched
  // to 1 locally, without setParamValueLive's previewParam, which would arm
  // the live processor before the bar wait is in place.
  armRecordAtNextBar: (nodeId: number, paramId: number) => Promise<void>;
  // Ctrl+click on a Mixer Mute: same local patch, no previewParam (which
  // would switch the live processor at once), then bridge.setMuteAtNextBar.
  setMuteAtNextBar: (nodeId: number, paramId: number, muted: boolean) => Promise<void>;
  mapParameter: (nodeId: number, paramId: number, exposed: boolean) => Promise<void>;

  // Modulation system: toggles whether a param has a Control input port
  // (§6.2's "or, if the user wants it externally modulatable, also creates
  // a Control input port" branch of "Map parameter") — see
  // ParamKnob's modulation-target toggle in DeviceNode.tsx.
  setControlTarget: (nodeId: number, paramId: number, enabled: boolean) => Promise<void>;

  // Node grouping: toggles whether a member node's param is mirrored as a
  // knob on its parent Group's own box — the "grp" button next to "mod" in
  // ParamKnob (DeviceNode.tsx).
  exposeGroupParam: (nodeId: number, paramId: number, enabled: boolean) => Promise<void>;

  // Sets a Control edge's additive depth (undo-tracked commit).
  setEdgeAmount: (edgeId: number, amount: number) => Promise<void>;
  // setEdgeAmount's live-drag counterpart — same optimistic-patch-then-
  // preview shape as setParamValueLive, for the amount knob's own drag ticks.
  setEdgeAmountLive: (edgeId: number, amount: number) => void;
  // Sets a Control edge's polarity (undo-tracked) — a single discrete toggle
  // click, not a drag gesture, so there's no *Live counterpart the way
  // setEdgeAmount has.
  setEdgeUnipolar: (edgeId: number, unipolar: boolean) => Promise<void>;
}

// Node kinds whose Arm (param 1) merges the captured take into the node's
// notes on disarm, backend side (finalizePianoRollTakes,
// finalizeMidiRecorderTakes). setParam returns no descriptor, so a disarm
// fetches the node back, or the editor shows no notes until a refresh.
export const TAKE_ARM_KINDS: ReadonlySet<string> = new Set(["pianoroll", "midiRecorder"]);
export const TAKE_ARM_PARAM_ID = 1;

export const createParamsSlice = (set: StoreSet, get: StoreGet): ParamsSlice => ({
  setParamValue: async (nodeId, paramId, value) => {
    await bridge.setParam(nodeId, paramId, value);
    const kind = get().nodes.find((n) => Number(n.id) === nodeId)?.data.kind;
    if (paramId === TAKE_ARM_PARAM_ID && value < 0.5 && kind !== undefined && TAKE_ARM_KINDS.has(kind)) {
      const patch = await bridge.getNodePatch(nodeId);
      if (patch) {
        set((s) => nodePatchState(patch, s.nodes, s.edges));
        return;
      }
    }
    // syncState(), not refresh() — setParamValueLive already patched this
    // param's (and, for a group-exposed mirror, a second node's) value
    // optimistically on every drag tick, so by the time this commit fires
    // nodes/edges already reflect the result; only canUndo/canRedo actually
    // needs confirming.
    await get().syncState();
  },

  setParamValueLive: (nodeId, paramId, value) => {
    set((s) => {
      const sourceNode = s.nodes.find((n) => Number(n.id) === nodeId);
      const sourceParam = sourceNode?.data.params.find((p) => p.id === paramId);

      // Node grouping: a param write can affect a SECOND node's descriptor
      // too — either the real source behind a Group's mirrored knob, or
      // (the other direction) the Group's own mirrored copy of a member
      // param being dragged directly — see GraphModel::setParam's two-way
      // sync comment. Patch both optimistically here so neither knob waits
      // for the commit's refresh() to catch up mid-drag.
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
    void bridge.previewParam(nodeId, paramId, value);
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

  // NodePatch, not refresh(): only this param's `exposed` flag changes.
  mapParameter: async (nodeId, paramId, exposed) => {
    const patch = await bridge.mapParameter(nodeId, paramId, exposed);
    if (!patch) {
      await get().syncState();
      return;
    }
    set((s) => nodePatchState(patch, s.nodes, s.edges));
  },

  // NodePatch, not refresh(): only this node's Control port and the param's
  // mappedControlPort change, plus any wire a disable dropped.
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
    // NodePatch over two nodes: the member and its parent Group's mirror.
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
    // Removing a mirror can drop an automation lane that targeted it.
    if (!enabled) void get().fetchArrangement();
  },

  setEdgeAmount: async (edgeId, amount) => {
    await bridge.setEdgeAmount(edgeId, amount);
    // syncState(), not refresh() — same rationale as setParamValue above:
    // setEdgeAmountLive already patched this edge's amount optimistically.
    await get().syncState();
  },

  setEdgeAmountLive: (edgeId, amount) => {
    set((s) => ({
      edges: s.edges.map((e) => (e.id !== String(edgeId) ? e : { ...e, data: { ...e.data!, amount } })),
    }));
    void bridge.previewEdgeAmount(edgeId, amount);
  },

  setEdgeUnipolar: async (edgeId, unipolar) => {
    await bridge.setEdgeUnipolar(edgeId, unipolar);
    await get().syncState();
    set((s) => ({
      edges: s.edges.map((e) => (e.id !== String(edgeId) ? e : { ...e, data: { ...e.data!, unipolar } })),
    }));
  },
});
