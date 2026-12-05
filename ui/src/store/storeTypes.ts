// Store-wide types shared by every slice.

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
// Carries `data`, so Control edge `amount` is reachable.
export type LoomEdge = Edge<EdgeDescriptor>;

// All slices combined.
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
