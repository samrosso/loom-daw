// Node grouping: create, ungroup, rename, and Group Input/Output ports.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace loom
{

std::vector<NodeId> ProjectController::collectGroupDescendants (NodeId groupId) const
{
    const auto* desc = graphModel.getNodeDescriptor (groupId);
    if (desc == nullptr || desc->kind != NodeKind::Group)
        return {};

    // Breadth-first over parentGroupId. `found` doubles as the queue: every
    // id appended is itself scanned for members further down, so a nested
    // group's own contents come along too. Group ids can never form a cycle
    // (a member's parentGroupId always names an already-existing group), so
    // this always terminates.
    std::vector<NodeId> found { groupId };
    for (size_t scanned = 0; scanned < found.size(); ++scanned)
    {
        const auto parentId = found[scanned];
        for (const auto& [memberId, memberDesc] : graphModel.getAllNodes())
            if (memberDesc.parentGroupId == parentId)
                found.push_back (memberId);
    }

    return { found.begin() + 1, found.end() };   // everything but `groupId` itself
}

NodeId ProjectController::createEmptyGroup (juce::Point<float> canvasPosition, NodeId parentGroupId, juce::String name)
{
    // createGroup()'s own node-creation portion, verbatim, minus the
    // member-reparenting and crossing-edge-rewire steps below it (there are
    // no members yet to reparent, and no pre-existing edges to rewire).
    NodeDescriptor group;
    group.id = nextNodeId++;
    group.kind = NodeKind::Group;
    group.canvasPosition = canvasPosition;
    group.parentGroupId = parentGroupId;
    group.name = name.isEmpty() ? "Group" : name;

    NodeDescriptor input;
    input.id = nextNodeId++;
    input.kind = NodeKind::GroupInput;
    input.parentGroupId = group.id;
    input.canvasPosition = canvasPosition + juce::Point<float> { -160.0f, 0.0f };

    NodeDescriptor output;
    output.id = nextNodeId++;
    output.kind = NodeKind::GroupOutput;
    output.parentGroupId = group.id;
    output.canvasPosition = canvasPosition + juce::Point<float> { 320.0f, 0.0f };

    graphModel.addNode (group);
    graphModel.addNode (input);
    graphModel.addNode (output);

    projectState.addNode (group);   // opens the ONE transaction for this whole operation
    projectState.appendNode (input);
    projectState.appendNode (output);

    return group.id;
}

NodeId ProjectController::createGroup (std::vector<NodeId> memberIds, juce::String name)
{
    if (memberIds.empty())
        return invalidNodeId;

    // Grouping reroutes a member's wires through the group boundary.
    for (const auto memberId : memberIds)
        if (freezeLocksNodeOrContents (memberId))
            return invalidNodeId;

    juce::Point<float> topLeft { std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
    float maxMemberX = std::numeric_limits<float>::lowest();

    for (const auto memberId : memberIds)
    {
        const auto* member = graphModel.getNodeDescriptor (memberId);
        if (member == nullptr)
        {
            juce::Logger::writeToLog ("ProjectController::createGroup: unknown member node " + juce::String (memberId));
            return invalidNodeId;
        }

        topLeft.x = juce::jmin (topLeft.x, member->canvasPosition.x);
        topLeft.y = juce::jmin (topLeft.y, member->canvasPosition.y);
        maxMemberX = juce::jmax (maxMemberX, member->canvasPosition.x);
    }

    NodeDescriptor group;
    group.id = nextNodeId++;
    group.kind = NodeKind::Group;
    group.canvasPosition = topLeft;
    group.name = name.isEmpty() ? "Group" : name;

    // Auto-created alongside the group, empty of ports until the user adds
    // some via addGroupPort — see NodeKind::Group's own comment for why
    // exactly one of each, not palette-spawnable on their own.
    NodeDescriptor input;
    input.id = nextNodeId++;
    input.kind = NodeKind::GroupInput;
    input.parentGroupId = group.id;
    input.canvasPosition = topLeft + juce::Point<float> { -160.0f, 0.0f };

    NodeDescriptor output;
    output.id = nextNodeId++;
    output.kind = NodeKind::GroupOutput;
    output.parentGroupId = group.id;
    // Anchored to the RIGHTMOST member's x, not topLeft.x - a group whose
    // members are spread out horizontally would otherwise place the output
    // in the middle of the member span instead of past its right edge.
    output.canvasPosition = { maxMemberX + 320.0f, topLeft.y };

    graphModel.addNode (group);
    graphModel.addNode (input);
    graphModel.addNode (output);

    // A member that's already a Group is allowed through unchanged — this
    // is how nesting one group inside another happens.
    for (const auto memberId : memberIds)
        graphModel.setNodeParentGroup (memberId, group.id);

    projectState.addNode (group);   // opens the ONE transaction for this whole operation
    projectState.appendNode (input);
    projectState.appendNode (output);

    for (const auto memberId : memberIds)
        projectState.setNodeParentGroup (memberId, group.id);

    // Any edge that already connected a member to something OUTSIDE the
    // new group must be rewritten to pass through Group Input/Output —
    // see this method's own doc comment in ProjectController.h for why a
    // direct edge left in place would be live but permanently invisible.
    // Collected into a local vector first: the loop below calls
    // graphModel.disconnect()/connect(), which mutate the very map
    // getAllEdges() returns a reference into.
    const std::unordered_set<NodeId> memberSet (memberIds.begin(), memberIds.end());

    std::vector<Edge> crossingEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
    {
        const bool fromIsMember = memberSet.count (edge.fromNode) != 0;
        const bool toIsMember = memberSet.count (edge.toNode) != 0;
        if (fromIsMember != toIsMember)
            crossingEdges.push_back (edge);
    }

    for (const auto& edge : crossingEdges)
    {
        const bool toIsMember = memberSet.count (edge.toNode) != 0;
        const NodeId memberNode = toIsMember ? edge.toNode : edge.fromNode;
        const PortId memberPort = toIsMember ? edge.toPort : edge.fromPort;
        const auto memberPortDirection = toIsMember ? PortDirection::In : PortDirection::Out;

        const auto* memberDesc = graphModel.getNodeDescriptor (memberNode);
        if (memberDesc == nullptr)
            continue;

        const PortDescriptor* memberPortDesc = nullptr;
        for (const auto& p : memberDesc->ports)
        {
            if (p.id == memberPort && p.direction == memberPortDirection)
            {
                memberPortDesc = &p;
                break;
            }
        }

        // Only Audio/Midi cross the boundary automatically — Control edges
        // are left exactly as they were (see this method's own doc comment
        // in ProjectController.h for why that's a deliberate, documented
        // scope limit rather than an oversight).
        if (memberPortDesc == nullptr || memberPortDesc->kind == PortKind::Control)
            continue;

        const NodeId ioNodeId = toIsMember ? input.id : output.id;
        const PortId newPortId = addGroupPortToTree (ioNodeId, memberPortDesc->kind, memberPortDesc->name, false);
        if (newPortId == 0)
            continue;

        graphModel.disconnect (edge.id);
        projectState.disconnectNoTransaction (edge.id);

        if (toIsMember)
        {
            // external -> Group (outer scope, boundary) ; GroupInput -> member (inner scope)
            const auto boundaryEdgeId = graphModel.connect (edge.fromNode, edge.fromPort, group.id, newPortId);
            if (boundaryEdgeId != invalidEdgeId)
                projectState.connectNoTransaction (boundaryEdgeId, edge.fromNode, edge.fromPort, group.id, newPortId);

            const auto innerEdgeId = graphModel.connect (input.id, newPortId, memberNode, memberPort);
            if (innerEdgeId != invalidEdgeId)
                projectState.connectNoTransaction (innerEdgeId, input.id, newPortId, memberNode, memberPort);
        }
        else
        {
            // member -> GroupOutput (inner scope) ; Group -> external (outer scope, boundary)
            const auto innerEdgeId = graphModel.connect (memberNode, memberPort, output.id, newPortId);
            if (innerEdgeId != invalidEdgeId)
                projectState.connectNoTransaction (innerEdgeId, memberNode, memberPort, output.id, newPortId);

            const auto boundaryEdgeId = graphModel.connect (group.id, newPortId, edge.toNode, edge.toPort);
            if (boundaryEdgeId != invalidEdgeId)
                projectState.connectNoTransaction (boundaryEdgeId, group.id, newPortId, edge.toNode, edge.toPort);
        }
    }

    return group.id;
}

bool ProjectController::ungroupNode (NodeId groupId)
{
    const auto* desc = graphModel.getNodeDescriptor (groupId);
    if (desc == nullptr || desc->kind != NodeKind::Group || freezeLocksNodeOrContents (groupId))
        return false;

    // Node grouping: ungrouping must not orphan the members — each one is
    // reparented to the group's own parentGroupId, so ungrouping a nested
    // group promotes its members one level up, not all the way to root.
    // The group's own Group Input/Output children are removed outright:
    // they're meaningless outside their own group. All one undo step. This
    // is the ONLY path that promotes members — removeNode() deletes them,
    // see its own comment. Collected into local vectors up front, before
    // any mutation: graphModel.removeNode()/setNodeParentGroup() below
    // mutate the very map getAllNodes() returns a live reference into, so
    // iterating it directly while mutating would be undefined behaviour.
    const NodeId promotionTarget = desc->parentGroupId;
    std::vector<NodeId> toRemove;
    std::vector<NodeId> toPromote;

    for (const auto& [memberId, memberDesc] : graphModel.getAllNodes())
    {
        if (memberDesc.parentGroupId != groupId)
            continue;

        if (memberDesc.kind == NodeKind::GroupInput || memberDesc.kind == NodeKind::GroupOutput)
            toRemove.push_back (memberId);
        else
            toPromote.push_back (memberId);
    }

    // Node grouping: every promoted member's own exposed-param mirror
    // lives on THIS group, which is about to disappear — clear each
    // one now, while `groupId` still resolves (setGroupParamExposed needs
    // to find it), so no promoted member is left with a dangling
    // exposedToGroup flag pointing at nothing. The persistence half is
    // deferred (see the loop after projectState.removeNode() below) so
    // it folds into the same one undo transaction as the rest of this
    // operation rather than opening its own.
    // Cascades outward too (unexposeGroupParamChain): a mirror on this group
    // re-exposed onto the next Group out would otherwise point at a node
    // that no longer exists.
    std::vector<GroupUnexpose> exposedMirrorsToRemove;
    for (const auto memberId : toPromote)
    {
        const auto* memberDesc = graphModel.getNodeDescriptor (memberId);
        if (memberDesc == nullptr)
            continue;

        std::vector<uint32_t> exposedParamIds;
        for (const auto& p : memberDesc->params)
            if (p.exposedToGroup)
                exposedParamIds.push_back (p.id);

        for (const auto paramId : exposedParamIds)
            for (auto& removal : unexposeGroupParamChain (memberId, paramId))
                exposedMirrorsToRemove.push_back (std::move (removal));
    }

    pluginGuiManager.closeEditor (groupId);
    graphModel.removeNode (groupId);
    projectState.removeNode (groupId);   // opens the ONE transaction for this whole operation

    // Group Input/Output are never plugin nodes, so closeEditor() here
    // is a harmless no-op — kept for the same defensive reason removeNode()
    // always calls it regardless of kind.
    // projectState.removeNodeNoTransaction(), not removeNode(): both
    // must fold into the transaction opened just above, not each open
    // their own.
    for (const auto memberId : toRemove)
    {
        pluginGuiManager.closeEditor (memberId);
        graphModel.removeNode (memberId);
        projectState.removeNodeNoTransaction (memberId);
    }

    for (const auto memberId : toPromote)
    {
        graphModel.setNodeParentGroup (memberId, promotionTarget);
        projectState.setNodeParentGroup (memberId, promotionTarget);
    }

    persistGroupUnexposes (exposedMirrorsToRemove, false);

    return true;
}

bool ProjectController::renameGroup (NodeId groupId, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (groupId);
    if (desc == nullptr || desc->kind != NodeKind::Group)
        return false;

    graphModel.setGroupName (groupId, name);
    projectState.setGroupName (groupId, name);
    return true;
}

PortId ProjectController::addGroupPortToTree (NodeId ioNodeId, PortKind kind, juce::String name, bool openTransaction)
{
    const auto* ioDesc = graphModel.getNodeDescriptor (ioNodeId);
    if (ioDesc == nullptr
        || (ioDesc->kind != NodeKind::GroupInput && ioDesc->kind != NodeKind::GroupOutput))
        return 0;

    const bool isInput = ioDesc->kind == NodeKind::GroupInput;

    PortId nextPortId = 1;
    for (const auto& p : ioDesc->ports)
        nextPortId = juce::jmax (nextPortId, p.id + 1);

    // The I/O node's own declared direction faces its members (see
    // NodeKind::Group's comment: GroupInput hands things TO members, so
    // its ports are Out; GroupOutput collects FROM members, so In).
    PortDescriptor ioPort { nextPortId, name, kind, isInput ? PortDirection::Out : PortDirection::In,
                            kind == PortKind::Audio ? 2 : 0 };

    auto ioPorts = ioDesc->ports;
    ioPorts.push_back (ioPort);
    graphModel.setNodePorts (ioNodeId, ioPorts, {});

    if (openTransaction)
        projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this whole operation
    else
        projectState.setNodePortsNoTransaction (ioNodeId, ioPorts, {});

    // Mirrored onto the parent Group's own port list with the SAME id but
    // the OPPOSITE direction — see GraphModel::wireLiveConnection's
    // resolveLiveEndpoint for exactly why.
    const auto* groupDesc = graphModel.getNodeDescriptor (ioDesc->parentGroupId);
    if (groupDesc != nullptr && groupDesc->kind == NodeKind::Group)
    {
        PortDescriptor groupPort { nextPortId, name, kind, isInput ? PortDirection::In : PortDirection::Out,
                                   kind == PortKind::Audio ? 2 : 0 };

        auto groupPorts = groupDesc->ports;
        groupPorts.push_back (groupPort);
        graphModel.setNodePorts (ioDesc->parentGroupId, groupPorts, {});
        projectState.setNodePortsNoTransaction (ioDesc->parentGroupId, groupPorts, {});
    }

    return nextPortId;
}

PortId ProjectController::addGroupPort (NodeId ioNodeId, PortKind kind, juce::String name)
{
    if (refuseFrozenEdit (ioNodeId, "addGroupPort"))
        return {};

    return addGroupPortToTree (ioNodeId, kind, name, true);
}

bool ProjectController::removeGroupPort (NodeId ioNodeId, PortId portId)
{
    if (refuseFrozenEdit (ioNodeId, "removeGroupPort"))
        return false;

    const auto* ioDesc = graphModel.getNodeDescriptor (ioNodeId);
    if (ioDesc == nullptr
        || (ioDesc->kind != NodeKind::GroupInput && ioDesc->kind != NodeKind::GroupOutput))
        return false;

    const bool exists = std::any_of (ioDesc->ports.begin(), ioDesc->ports.end(),
                                     [portId] (const PortDescriptor& p) { return p.id == portId; });
    if (! exists)
        return false;

    std::vector<PortDescriptor> ioPorts;
    for (const auto& p : ioDesc->ports)
        if (p.id != portId)
            ioPorts.push_back (p);

    graphModel.setNodePorts (ioNodeId, ioPorts, {});
    projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this whole operation

    const auto* groupDesc = graphModel.getNodeDescriptor (ioDesc->parentGroupId);
    if (groupDesc != nullptr && groupDesc->kind == NodeKind::Group)
    {
        std::vector<PortDescriptor> groupPorts;
        for (const auto& p : groupDesc->ports)
            if (p.id != portId)
                groupPorts.push_back (p);

        graphModel.setNodePorts (ioDesc->parentGroupId, groupPorts, {});
        projectState.setNodePortsNoTransaction (ioDesc->parentGroupId, groupPorts, {});
    }

    return true;
}

bool ProjectController::renameGroupPort (NodeId ioNodeId, PortId portId, juce::String name)
{
    const auto* ioDesc = graphModel.getNodeDescriptor (ioNodeId);
    if (ioDesc == nullptr
        || (ioDesc->kind != NodeKind::GroupInput && ioDesc->kind != NodeKind::GroupOutput))
        return false;

    auto ioPorts = ioDesc->ports;
    bool found = false;
    for (auto& p : ioPorts)
    {
        if (p.id == portId)
        {
            p.name = name;
            found = true;
            break;
        }
    }

    if (! found)
        return false;

    graphModel.setNodePorts (ioNodeId, ioPorts, {});
    projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this whole operation

    const auto* groupDesc = graphModel.getNodeDescriptor (ioDesc->parentGroupId);
    if (groupDesc != nullptr && groupDesc->kind == NodeKind::Group)
    {
        auto groupPorts = groupDesc->ports;
        for (auto& p : groupPorts)
        {
            if (p.id == portId)
            {
                p.name = name;
                break;
            }
        }

        graphModel.setNodePorts (ioDesc->parentGroupId, groupPorts, {});
        projectState.setNodePortsNoTransaction (ioDesc->parentGroupId, groupPorts, {});
    }

    return true;
}

} // namespace loom
