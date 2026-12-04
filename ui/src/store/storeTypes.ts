// Store-wide types: React Flow node/edge aliases, the combined
// GraphStore and the set/get pair every slice receives.

import type { Edge, Node } from "@xyflow/react";
import type { EdgeDescriptor, NodeDescriptor } from "@/types";
import type { StoreApi } from "zustand";
import type { GraphSlice } from "./graphSlice";
import type { SelectionSlice } from "./selectionSlice";
import type { GroupsSlice } from "./groupsSlice";
import type { PresetsSlice } from "./presetsSlice";
import type { ParamsSlice } from "./paramsSlice";
import type { NodeEditsSlice } from "./nodeEditsSlice";
import type { DrumKitSlice } from "./drumKitSlice";
import type { RecordingSlice } from "./recordingSlice";
import type { PluginsSlice } from "./pluginsSlice";
import type { MidiSlice } from "./midiSlice";
import type { SettingsSlice } from "./settingsSlice";
import type { PanelsSlice } from "./panelsSlice";
import type { ArrangementSlice } from "./arrangementSlice";
import type { TransportSlice } from "./transportSlice";
import type { FilesSlice } from "./filesSlice";
import type { BridgeEventsSlice } from "./bridgeEventsSlice";

export type LoomNode = Node<NodeDescriptor>;
// Parameterized (not just the bare `Edge`) so a Control edge's `amount` is
// reachable from `data` — see toFlowEdge in flow.ts and ParamKnob's modulation
// sub-row (DeviceNode.tsx), which reads it straight from this store's
// `edges` list keyed by target port, the same way node UI already reads
// NodeDescriptor fields off `LoomNode.data`.
export type LoomEdge = Edge<EdgeDescriptor>;

// The whole store: every slice in ui/src/store/*Slice.ts, combined.
export interface GraphStore
  extends GraphSlice,
    SelectionSlice,
    GroupsSlice,
    PresetsSlice,
    ParamsSlice,
    NodeEditsSlice,
    DrumKitSlice,
    RecordingSlice,
    PluginsSlice,
    MidiSlice,
    SettingsSlice,
    PanelsSlice,
    ArrangementSlice,
    TransportSlice,
    FilesSlice,
    BridgeEventsSlice {}

export type StoreSet = StoreApi<GraphStore>["setState"];
export type StoreGet = StoreApi<GraphStore>["getState"];
