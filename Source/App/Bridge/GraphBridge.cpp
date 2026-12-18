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
    r.add ("removeNodes", this, &GraphBridge::handleRemoveNodes);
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
    r.add ("getNodePorts", this, &GraphBridge::handleGetNodePorts);
    r.add ("dumpProjectXml", this, &GraphBridge::handleDumpProjectXml);
    // Lets the frontend write to loom.log.
    r.add ("logMessage", this, &GraphBridge::handleLogMessage);
    r.add ("setControlTarget", this, &GraphBridge::handleSetControlTarget);
    r.add ("setEdgeAmount", this, &GraphBridge::handleSetEdgeAmount);
    r.add ("previewEdgeAmount", this, &GraphBridge::handlePreviewEdgeAmount);
    r.add ("setEdgeUnipolar", this, &GraphBridge::handleSetEdgeUnipolar);
}

// Replies with a delta plus newNodeId. Bare 0 on failure.
// A full refresh() freezes for seconds on heavy graphs.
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
    // 0 means root.
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    // Honours a "default" preset saved for this kind.
    // Rate and block size only matter then.
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);

    const auto before = snapshotGraphTopology();
    const auto id = controller.addNodeWithDefaultPreset (*kind, position, parentGroupId, sampleRate, blockSize);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (id));
    return delta;
}

// Removing a Group cascades to members and edges.
// The topology diff reports that. Null on bad args.
juce::var GraphBridge::handleRemoveNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var();

    const auto before = snapshotGraphTopology();
    controller.removeNode (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return graphDeltaToVar (before);
}

juce::var GraphBridge::handleRemoveNodes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1) || ! args[0].isArray())
        return juce::var();

    std::vector<NodeId> ids;
    for (const auto& idVar : *args[0].getArray())
        ids.push_back (static_cast<NodeId> (static_cast<int64_t> (idVar)));

    const auto before = snapshotGraphTopology();
    controller.removeNodes (ids);
    return graphDeltaToVar (before);
}

// Args: `(nodeId, from, fromPort, to, toPort)`. One undo step.
// Replies with a delta plus newEdgeId. Null when refused.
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

    // False when refused, e.g. frozen wires. Frontend keeps it.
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

// Replies with a delta plus newNodeIds, in request order.
// Internal edges are re-created at unpredictable ids.
// Failed source ids are omitted. Null on bad args.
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

    // Omitted keeps each parent; 0 is the root.
    std::optional<NodeId> targetParent;
    if (args.size() > 3 && ! args[3].isVoid() && ! args[3].isUndefined())
        targetParent = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto before = snapshotGraphTopology();
    const auto newIds = controller.duplicateNodes (ids, offset, sampleRate, blockSize, targetParent);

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

// Replies with a delta plus groupId.
// Boundary edges are rewired at unpredictable ids.
// Null on bad args or empty or unknown members.
juce::var GraphBridge::handleCreateGroup (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var();

    std::vector<NodeId> memberIds;
    if (const auto* idsArray = args[0].getArray())
        for (const auto& idVar : *idsArray)
            memberIds.push_back (static_cast<NodeId> (static_cast<int64_t> (idVar)));

    // Outer groups may lose mirror knobs.
    const auto ancestors = memberIds.empty() ? std::vector<NodeId> {}
                                             : graphwire::ancestorGroupIds (controller, memberIds.front());
    const auto before = snapshotGraphTopology();
    const auto groupId = controller.createGroup (memberIds, args[1].toString());
    if (groupId == invalidNodeId)
        return juce::var();

    auto delta = graphDeltaToVar (before, ancestors);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("groupId", static_cast<int64_t> (groupId));
    return delta;
}

// Palette "Group" with no preset. Null only on bad args.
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

    // GraphDelta: members land in `reparented`. Null on failure.
    const auto groupId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    // Outer groups lose mirror knobs. updatedNodes carries ancestors.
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

    // NodePatch of I/O node and parent, plus port id.
    // Bare 0 on failure.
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

    // removedEdgeIds carries wires on either side of the port.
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

// Returns success only. The frontend then calls refresh().
juce::var GraphBridge::handleSetGroupParamExposed (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const bool enabled = static_cast<bool> (args[2]);

    // Patches the member and its parent Group.
    const auto* member = controller.getGraphModel().getNodeDescriptor (nodeId);
    const auto parentGroupId = member != nullptr ? member->parentGroupId : invalidNodeId;
    const auto before = snapshotGraphTopology();
    if (! controller.setGroupParamExposed (nodeId, paramId, enabled).has_value())
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before, { parentGroupId });
}

// Returns a node patch with port, mapping and dropped wires.
juce::var GraphBridge::handleSetControlTarget (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const bool enabled = static_cast<bool> (args[2]);

    const auto before = snapshotGraphTopology();
    const auto port = controller.setControlTarget (nodeId, paramId, enabled);
    if (! port.has_value())
        return juce::var (false);
    auto patch = graphwire::nodePatchToVar (controller, nodeId, before);
    if (auto* obj = patch.getDynamicObject(); obj != nullptr && enabled)
        obj->setProperty ("newPortId", static_cast<int> (port->id));
    return patch;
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

// Undo and redo reply with a GraphDelta.
// It includes nodes and edges touched in place.
// `full` means everything rebuilt, so the frontend refetches.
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
    // Undo rebuilds the graph a freeze or export is playing.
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

// handleGetGraphState() without the costly nodes and edges walk.
// See store.ts syncState() for which edits use it.
juce::var GraphBridge::handleGetSyncState() const
{
    auto* state = new juce::DynamicObject();
    state->setProperty ("canUndo", controller.canUndo());
    state->setProperty ("canRedo", controller.canRedo());
    state->setProperty ("tempo", controller.getTempo());
    state->setProperty ("isPlaying", controller.isPlaying());
    return juce::var (state);
}

// Returns one new edge plus sync scalars.
// A full nodes walk freezes the UI on heavy graphs.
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

// One node's NodePatch, for changes only known by push.
// removedEdgeIds is always empty. false for unknown node.
juce::var GraphBridge::handleGetNodePatch (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return graphwire::nodePatchToVar (controller, nodeId, snapshotGraphTopology());
}

// A compact port table for Control API clients.
// Control inputs name the param they modulate.
juce::var GraphBridge::handleGetNodePorts (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto* desc = controller.getGraphModel().getNodeDescriptor (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    if (desc == nullptr)
        return juce::var (false);

    juce::Array<juce::var> ports;
    for (const auto& port : desc->ports)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("id", static_cast<int> (port.id));
        obj->setProperty ("name", port.name);
        obj->setProperty ("kind", graphwire::portKindToString (port.kind));
        obj->setProperty ("direction", port.direction == PortDirection::In ? "in" : "out");
        for (const auto& param : desc->params)
            if (port.direction == PortDirection::In && param.mappedControlPort == port.id)
                obj->setProperty ("paramId", static_cast<int> (param.id));
        ports.add (juce::var (obj));
    }
    return juce::var (ports);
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
