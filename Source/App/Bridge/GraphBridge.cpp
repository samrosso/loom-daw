#include "GraphBridge.h"
#include "BridgeArgs.h"
#include "../../Nodes/NodeKindTraits.h"

namespace loom
{

using namespace bridge;

void GraphBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("addNode", this, &GraphBridge::handleAddNode);
    r.add ("removeNode", this, &GraphBridge::handleRemoveNode);
    r.add ("dissolveNode", this, &GraphBridge::handleDissolveNode);
    r.add ("renameNode", this, &GraphBridge::handleRenameNode);
    r.add ("setNodeColor", this, &GraphBridge::handleSetNodeColor);
    r.add ("connectEdge", this, &GraphBridge::handleConnectEdge);
    r.add ("disconnectEdge", this, &GraphBridge::handleDisconnectEdge);
    r.add ("setParam", this, &GraphBridge::handleSetParam);
    r.add ("previewParam", this, &GraphBridge::handlePreviewParam);
    r.add ("moveNode", this, &GraphBridge::handleMoveNode);
    r.add ("moveNodes", this, &GraphBridge::handleMoveNodes);
    r.add ("spliceNodeOntoEdge", this, &GraphBridge::handleSpliceNodeOntoEdge);
    r.add ("setNodeAudioThreadOnly", this, &GraphBridge::handleSetNodeAudioThreadOnly);
    r.add ("setNodeInOverview", this, &GraphBridge::handleSetNodeInOverview);
    r.add ("setOverviewNodePosition", this, &GraphBridge::handleSetOverviewNodePosition);
    r.add ("setOverviewNodePositions", this, &GraphBridge::handleSetOverviewNodePositions);
    r.add ("duplicateNode", this, &GraphBridge::handleDuplicateNode);
    r.add ("duplicateNodes", this, &GraphBridge::handleDuplicateNodes);
    r.add ("createGroup", this, &GraphBridge::handleCreateGroup);
    r.add ("createEmptyGroup", this, &GraphBridge::handleCreateEmptyGroup);
    r.add ("ungroupNode", this, &GraphBridge::handleUngroupNode);
    r.add ("renameGroup", this, &GraphBridge::handleRenameGroup);
    r.add ("addGroupPort", this, &GraphBridge::handleAddGroupPort);
    r.add ("removeGroupPort", this, &GraphBridge::handleRemoveGroupPort);
    r.add ("renameGroupPort", this, &GraphBridge::handleRenameGroupPort);
    r.add ("setGroupParamExposed", this, &GraphBridge::handleSetGroupParamExposed);
    r.add ("undo", this, &GraphBridge::handleUndo);
    r.add ("redo", this, &GraphBridge::handleRedo);
    r.add ("getGraphState", this, &GraphBridge::handleGetGraphState);
    r.add ("getSyncState", this, &GraphBridge::handleGetSyncState);
    r.add ("getEdgeState", this, &GraphBridge::handleGetEdgeState);
    r.add ("getNodePatch", this, &GraphBridge::handleGetNodePatch);
    r.add ("dumpProjectXml", this, &GraphBridge::handleDumpProjectXml);
    // Dev/debug affordance: lets the frontend (notably SelfTestPanel) put a
    // line in loom.log, so results are grep-able without reading a screenshot.
    r.add ("logMessage", this, &GraphBridge::handleLogMessage);
    r.add ("setControlTarget", this, &GraphBridge::handleSetControlTarget);
    r.add ("setEdgeAmount", this, &GraphBridge::handleSetEdgeAmount);
    r.add ("previewEdgeAmount", this, &GraphBridge::handlePreviewEdgeAmount);
    r.add ("setEdgeUnipolar", this, &GraphBridge::handleSetEdgeUnipolar);
}

// Returns a GraphTopologySnapshot-diffed delta (addedNodes carries the new
// node's full descriptor) plus `newNodeId`, not just the id, so store.ts's
// addNodeAt() can patch its local state via applyGraphDelta() instead of a
// full refresh(). On a heavy-plugin graph that full getGraphState() walk is
// seconds of frozen message thread per palette drop; the added node itself
// is cheap to serialize (a palette node has ~0 params). Same delta+id shape
// as handleDuplicateNodes. Bare `0` on bad args / unknown kind (the
// frontend treats a missing newNodeId as failure).
juce::var GraphBridge::handleAddNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (0);

    const auto kind = nodeKindFromString (args[0].toString());
    if (! kind.has_value())
    {
        juce::Logger::writeToLog ("addNode: unknown kind \"" + args[0].toString() + "\"");
        return juce::var (0);
    }

    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };
    // Node grouping: 0 (invalidNodeId) = root. See ui/src/store.ts's
    // groupViewStack, the frontend's source for this argument.
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    // addNodeWithDefaultPreset(), not addNode(): a palette/context-menu
    // drop honours a "default" preset saved for this kind (right-click >
    // Make Default Preset). sampleRate/blockSize are only consulted when
    // such a preset exists and pulls in the createNodeFromPreset() path.
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);

    const auto before = snapshotGraphTopology();
    const auto id = controller.addNodeWithDefaultPreset (*kind, position, parentGroupId, sampleRate, blockSize);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (id));
    return delta;
}

// Returns a GraphTopologySnapshot-diffed delta (see BridgeModule.h's
// comment on graphDeltaToVar), not a bare bool: removing a Group node
// cascades (its GroupInput/GroupOutput children, its ordinary members, and
// recursively any nested group's contents; see
// ProjectController::removeNode's Group branch), and any edge touching a
// removed node disappears with it. Diffing the graph's before/after state
// reports that cascade exactly, without the frontend re-implementing it;
// see store.ts's onNodesDelete. Null on bad args.
juce::var GraphBridge::handleRemoveNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var();

    const auto before = snapshotGraphTopology();
    controller.removeNode (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return graphDeltaToVar (before);
}

// Args: (nodeId, from, fromPort, to, toPort). One undo step, see
// ProjectController::dissolveNode. Returns the same diffed GraphDelta as
// handleRemoveNode, whose addedEdges carries the bridging wire, plus
// `newEdgeId`. Null when refused or on bad args.
juce::var GraphBridge::handleDissolveNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 5))
        return juce::var();

    const auto before = snapshotGraphTopology();
    const auto edgeId = controller.dissolveNode (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                                 static_cast<NodeId> (static_cast<int64_t> (args[1])),
                                                 static_cast<PortId> (static_cast<int> (args[2])),
                                                 static_cast<NodeId> (static_cast<int64_t> (args[3])),
                                                 static_cast<PortId> (static_cast<int> (args[4])));
    if (edgeId == invalidEdgeId)
        return juce::var();

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newEdgeId", static_cast<int64_t> (edgeId));
    return delta;
}

juce::var GraphBridge::handleRenameNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.renameNode (nodeId, args[1].toString()));
}

juce::var GraphBridge::handleSetNodeColor (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setNodeColor (nodeId, args[1].toString()));
}

juce::var GraphBridge::handleConnectEdge (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (0);

    const auto from = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto fromPort = static_cast<PortId> (static_cast<int> (args[1]));
    const auto to = static_cast<NodeId> (static_cast<int64_t> (args[2]));
    const auto toPort = static_cast<PortId> (static_cast<int> (args[3]));

    const auto id = controller.connectEdge (from, fromPort, to, toPort);
    return juce::var (static_cast<int64_t> (id));
}

juce::var GraphBridge::handleDisconnectEdge (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // False when refused (a frozen set's wire), so the frontend keeps it.
    return juce::var (controller.disconnectEdge (static_cast<EdgeId> (static_cast<int64_t> (args[0]))));
}

juce::var GraphBridge::handleSetParam (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const auto value = static_cast<float> (static_cast<double> (args[2]));

    controller.setParam (nodeId, paramId, value);
    return juce::var (true);
}

juce::var GraphBridge::handlePreviewParam (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const auto value = static_cast<float> (static_cast<double> (args[2]));

    controller.previewParam (nodeId, paramId, value);
    return juce::var (true);
}

juce::var GraphBridge::handleMoveNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };

    controller.moveNode (nodeId, position);
    return juce::var (true);
}

juce::var GraphBridge::handleMoveNodes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    controller.moveNodes (nodeMovesFromVar (args[0]));
    return juce::var (true);
}

juce::var GraphBridge::handleSpliceNodeOntoEdge (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 6))
        return juce::var();

    const auto legs = controller.spliceNodeOntoEdge (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                                     static_cast<EdgeId> (static_cast<int64_t> (args[1])),
                                                     static_cast<PortId> (static_cast<int> (args[2])),
                                                     static_cast<PortId> (static_cast<int> (args[3])),
                                                     nodeMovesFromVar (args[4]),
                                                     static_cast<bool> (args[5]));
    if (! legs.has_value())
        return juce::var();

    auto* result = new juce::DynamicObject();
    result->setProperty ("firstEdgeId", static_cast<int64_t> (legs->first));
    result->setProperty ("secondEdgeId", static_cast<int64_t> (legs->second));
    return juce::var (result);
}

juce::var GraphBridge::handleSetNodeAudioThreadOnly (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    controller.setNodeAudioThreadOnly (static_cast<NodeId> (static_cast<int64_t> (args[0])), static_cast<bool> (args[1]));
    return juce::var (true);
}

juce::var GraphBridge::handleSetNodeInOverview (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto inOverview = static_cast<bool> (args[1]);

    controller.setNodeInOverview (nodeId, inOverview);
    return juce::var (true);
}

juce::var GraphBridge::handleSetOverviewNodePosition (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };

    controller.setOverviewNodePosition (nodeId, position);
    return juce::var (true);
}

juce::var GraphBridge::handleSetOverviewNodePositions (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    controller.setOverviewNodePositions (nodeMovesFromVar (args[0]));
    return juce::var (true);
}

juce::var GraphBridge::handleDuplicateNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (0);

    const auto id = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const juce::Point<float> offset { static_cast<float> (static_cast<double> (args[1])),
                                      static_cast<float> (static_cast<double> (args[2])) };

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto newId = controller.duplicateNode (id, offset, sampleRate, blockSize);
    return juce::var (static_cast<int64_t> (newId));
}

// Returns a GraphTopologySnapshot-diffed delta, not just the new node ids:
// duplicateNodes() also re-creates any edge whose endpoints are both within
// the duplicated set (reconnectDuplicatedInternalEdges), at ids the caller
// can't know in advance. The delta's addedEdges covers those, so store.ts's
// duplicateNodes() can patch its local nodes/edges arrays directly instead
// of a full refresh(). `newNodeIds` rides alongside the delta (in request
// order, duplicates of unknown/failed source ids omitted) so the frontend
// can re-select exactly the new nodes without re-deriving that order from
// addedNodes' unordered array. Null on bad args.
juce::var GraphBridge::handleDuplicateNodes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var();

    std::vector<NodeId> ids;
    if (const auto* idsArray = args[0].getArray())
        for (const auto& idVar : *idsArray)
            ids.push_back (static_cast<NodeId> (static_cast<int64_t> (idVar)));

    const juce::Point<float> offset { static_cast<float> (static_cast<double> (args[1])),
                                      static_cast<float> (static_cast<double> (args[2])) };

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto before = snapshotGraphTopology();
    const auto newIds = controller.duplicateNodes (ids, offset, sampleRate, blockSize);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
    {
        juce::var newNodeIds { juce::Array<juce::var>{} };
        for (const auto newId : newIds)
            newNodeIds.append (juce::var (static_cast<int64_t> (newId)));
        obj->setProperty ("newNodeIds", newNodeIds);
    }
    return delta;
}

// Returns a GraphTopologySnapshot-diffed delta, not just the new group id:
// createGroup() adds three new nodes (Group + its GroupInput/GroupOutput)
// and rewires every edge crossing the new boundary into two new edges
// through Group Input/Output, removing the original, all at ids the caller
// can't predict (see ProjectController::createGroup: each boundary port is
// created on demand, per crossing edge). The delta's addedNodes/addedEdges/
// removedEdgeIds/reparented cover all of that, so store.ts's
// groupSelection() can patch its local state directly instead of a full
// refresh(). `groupId` rides alongside the delta for which addedNodes entry
// to select. Null on bad args or if createGroup() failed (empty/unknown
// memberIds).
juce::var GraphBridge::handleCreateGroup (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var();

    std::vector<NodeId> memberIds;
    if (const auto* idsArray = args[0].getArray())
        for (const auto& idVar : *idsArray)
            memberIds.push_back (static_cast<NodeId> (static_cast<int64_t> (idVar)));

    const auto before = snapshotGraphTopology();
    const auto groupId = controller.createGroup (memberIds, args[1].toString());
    if (groupId == invalidNodeId)
        return juce::var();

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("groupId", static_cast<int64_t> (groupId));
    return delta;
}

// The Palette's "Group" entry, dragged as an empty row with no preset path.
// See ProjectController::createEmptyGroup. Always succeeds (no member list
// to reject), so unlike handleCreateGroup this never returns null for bad
// topology, only for a malformed args array.
juce::var GraphBridge::handleCreateEmptyGroup (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var();

    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[0])),
                                        static_cast<float> (static_cast<double> (args[1])) };
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[2]));

    const auto before = snapshotGraphTopology();
    const auto groupId = controller.createEmptyGroup (position, parentGroupId);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("groupId", static_cast<int64_t> (groupId));
    return delta;
}

juce::var GraphBridge::handleUngroupNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var();

    // A GraphDelta, not a bare bool, so store.ts's ungroupSelection can patch
    // its local state instead of a full getGraphState() refetch: the group
    // and its Group Input/Output land in removedNodeIds, their edges in
    // removedEdgeIds, and every promoted member in `reparented`. Null on
    // failure (not a Group, bad args).
    const auto groupId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    // A group exposing params to an outer Group loses those mirror knobs
    // along with itself; updatedNodes carries every ancestor's fresh
    // descriptor so the frontend never needs a full refetch for it.
    const auto ancestors = graphwire::ancestorGroupIds (controller, groupId);
    const auto before = snapshotGraphTopology();
    if (! controller.ungroupNode (groupId))
        return juce::var();

    return graphDeltaToVar (before, ancestors);
}

juce::var GraphBridge::handleRenameGroup (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto groupId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.renameGroup (groupId, args[1].toString()));
}

juce::var GraphBridge::handleAddGroupPort (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (0);

    const auto ioNodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto kind = portKindFromString (args[1].toString());
    if (! kind.has_value())
    {
        juce::Logger::writeToLog ("addGroupPort: unknown port kind \"" + args[1].toString() + "\"");
        return juce::var (0);
    }

    // NodePatch over the I/O node and its parent Group, the only two nodes
    // addGroupPortToTree touches, plus the new port id. Still a bare 0 on
    // failure.
    const auto* ioDesc = controller.getGraphModel().getNodeDescriptor (ioNodeId);
    const auto parentGroupId = ioDesc != nullptr ? ioDesc->parentGroupId : invalidNodeId;
    const auto before = snapshotGraphTopology();
    const auto portId = controller.addGroupPort (ioNodeId, *kind, args[2].toString());
    if (portId == 0)
        return juce::var (0);

    auto patch = graphwire::nodePatchToVar (controller, ioNodeId, before, { parentGroupId });
    if (auto* obj = patch.getDynamicObject())
        obj->setProperty ("portId", static_cast<int> (portId));
    return patch;
}

juce::var GraphBridge::handleRemoveGroupPort (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    // Same two-node NodePatch as handleAddGroupPort; removedEdgeIds carries
    // whatever wire was plugged into either side of the port.
    const auto ioNodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    const auto* ioDesc = controller.getGraphModel().getNodeDescriptor (ioNodeId);
    const auto parentGroupId = ioDesc != nullptr ? ioDesc->parentGroupId : invalidNodeId;
    const auto before = snapshotGraphTopology();
    if (! controller.removeGroupPort (ioNodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, ioNodeId, before, { parentGroupId });
}

juce::var GraphBridge::handleRenameGroupPort (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto ioNodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    return juce::var (controller.renameGroupPort (ioNodeId, portId, args[2].toString()));
}

// Node grouping: same shape as handleSetControlTarget (Modulation system,
// below). Returns just a success flag; the frontend follows up with a
// refresh() to pick up the new/removed mirror param on the parent Group and
// the exposedToGroup flag on the source.
juce::var GraphBridge::handleSetGroupParamExposed (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const bool enabled = static_cast<bool> (args[2]);

    // Node patch over TWO nodes: the member's exposedToGroup flag and its
    // parent Group's mirror knob (plus, on disable, the mirror's Control
    // port and any wire into it).
    const auto* member = controller.getGraphModel().getNodeDescriptor (nodeId);
    const auto parentGroupId = member != nullptr ? member->parentGroupId : invalidNodeId;
    const auto before = snapshotGraphTopology();
    if (! controller.setGroupParamExposed (nodeId, paramId, enabled).has_value())
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before, { parentGroupId });
}

// Modulation system: returns a node patch (same as setPluginBusEnabled
// above) carrying the new/removed Control port, the param's
// mappedControlPort field, and any wire a disable dropped, so the frontend
// swaps in this one node instead of refetching the whole graph.
juce::var GraphBridge::handleSetControlTarget (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const bool enabled = static_cast<bool> (args[2]);

    const auto before = snapshotGraphTopology();
    if (! controller.setControlTarget (nodeId, paramId, enabled).has_value())
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var GraphBridge::handleSetEdgeAmount (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (args[0]));
    const auto amount = static_cast<float> (static_cast<double> (args[1]));

    controller.setEdgeAmount (edgeId, amount);
    return juce::var (true);
}

juce::var GraphBridge::handlePreviewEdgeAmount (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (args[0]));
    const auto amount = static_cast<float> (static_cast<double> (args[1]));

    controller.previewEdgeAmount (edgeId, amount);
    return juce::var (true);
}

juce::var GraphBridge::handleSetEdgeUnipolar (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (args[0]));
    const bool unipolar = static_cast<bool> (args[1]);

    controller.setEdgeUnipolar (edgeId, unipolar);
    return juce::var (true);
}

// Undo and redo reply with a GraphDelta, not a bare true: adds and removes
// from the topology diff, plus every node and edge the step touched in
// place. The frontend patches that in rather than refetching the whole
// graph. `full` is set when the step rebuilt everything, and the frontend
// refetches as it always did.
juce::var GraphBridge::undoRedoReply (const GraphTopologySnapshot& before) const
{
    const auto& outcome = controller.getLastUndoOutcome();
    auto reply = graphDeltaToVar (before, outcome.touchedNodeIds, outcome.touchedEdgeIds);
    if (auto* obj = reply.getDynamicObject())
        obj->setProperty ("full", outcome.fullRebuild);
    return reply;
}

juce::var GraphBridge::handleUndo()
{
    // An undo rebuilds the graph a freeze render or export is playing.
    if (ctx.offlineRenderActive)
        return juce::var (false);

    const auto before = snapshotGraphTopology();
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    controller.undo (sampleRate, blockSize);
    ctx.projectChanged (ProjectChange::undoRedo);
    return undoRedoReply (before);
}

juce::var GraphBridge::handleRedo()
{
    if (ctx.offlineRenderActive)
        return juce::var (false);

    const auto before = snapshotGraphTopology();
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    controller.redo (sampleRate, blockSize);
    ctx.projectChanged (ProjectChange::undoRedo);
    return undoRedoReply (before);
}

juce::var GraphBridge::handleGetGraphState() const
{
    return graphwire::graphStateToVar (controller);
}

// Lightweight counterpart to handleGetGraphState() above: canUndo/canRedo/
// tempo/isPlaying only, skipping the nodes/edges walk that dominates that
// call's cost on a large graph. store.ts's syncState() calls this instead
// of a full refresh() after an edit whose optimistic local patch already
// accounts for every node/edge it could have touched. See that function for
// which edits qualify.
juce::var GraphBridge::handleGetSyncState() const
{
    auto* state = new juce::DynamicObject();
    state->setProperty ("canUndo", controller.canUndo());
    state->setProperty ("canRedo", controller.canRedo());
    state->setProperty ("tempo", controller.getTempo());
    state->setProperty ("isPlaying", controller.isPlaying());
    return juce::var (state);
}

// store.ts's onConnect() used to follow every connectEdge() with a full
// refresh() (handleGetGraphState()) just to learn the new edge's
// descriptor. On a graph with a few heavy PluginInstance nodes (thousands
// of exposed params each), that full nodes walk is what made "wire two
// nodes together" freeze the UI, the same bug handleGetSyncState() above
// fixed for param/position edits. This returns only the one edge
// connectEdge() just created (edgeToVar() has no node/param lookups) plus
// the same sync scalars, so onConnect() can patch its local edges array
// directly.
juce::var GraphBridge::handleGetEdgeState (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 1))
        return juce::var();

    const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (args[0]));
    const auto* edge = controller.getGraphModel().getEdge (edgeId);
    if (edge == nullptr)
        return juce::var();

    auto* state = new juce::DynamicObject();
    state->setProperty ("edge", edgeToVar (*edge));
    state->setProperty ("canUndo", controller.canUndo());
    state->setProperty ("canRedo", controller.canRedo());
    state->setProperty ("tempo", controller.getTempo());
    state->setProperty ("isPlaying", controller.isPlaying());
    return juce::var (state);
}

// Node counterpart of handleGetEdgeState: one node's fresh descriptor as a
// NodePatch, for a change the frontend only learns about from a push (a
// Resampler section drained by the 30Hz poll). The snapshot is taken now,
// so removedEdgeIds is always empty. False for an unknown node.
juce::var GraphBridge::handleGetNodePatch (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return graphwire::nodePatchToVar (controller, nodeId, snapshotGraphTopology());
}

juce::var GraphBridge::handleDumpProjectXml() const
{
    return juce::var (controller.dumpProjectXml());
}

juce::var GraphBridge::handleLogMessage (const juce::Array<juce::var>& args)
{
    if (hasArgs (args, 1))
        juce::Logger::writeToLog ("[frontend] " + args[0].toString());
    return juce::var (true);
}

} // namespace loom
