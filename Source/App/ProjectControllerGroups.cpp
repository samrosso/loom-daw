// Node grouping: create, ungroup, rename, and Group Input/Output ports.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_set>

namespace loom
{

namespace
{
    PortDirection groupMirrorDirection (const NodeDescriptor& ioNode)
    {
        return ioNode.kind == NodeKind::GroupInput ? PortDirection::In : PortDirection::Out;
    }
}

std::vector<NodeId> ProjectController::collectGroupDescendants (NodeId groupId) const
{
    const auto* desc = graphModel.getNodeDescriptor (groupId);
    if (desc == nullptr || desc->kind != NodeKind::Group)
        return {};

    // Breadth-first; `found` doubles as the queue.
    // Group ids can't cycle, so it terminates.
    std::vector<NodeId> found { groupId };
    for (size_t scanned = 0; scanned < found.size(); ++scanned)
    {
        const auto parentId = found[scanned];
        for (const auto& [memberId, memberDesc] : graphModel.getAllNodes())
            if (memberDesc.parentGroupId == parentId)
                found.push_back (memberId);
    }

    return { found.begin() + 1, found.end() };   // everything but `groupId` itself.
}

NodeId ProjectController::createEmptyGroup (juce::Point<float> canvasPosition, NodeId parentGroupId, juce::String name)
{
    // createGroup() without members to reparent.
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

    projectState.addNode (group);   // opens the ONE transaction for this operation.
    projectState.appendNode (input);
    projectState.appendNode (output);

    return group.id;
}

NodeId ProjectController::createGroup (std::vector<NodeId> requestedIds, juce::String name)
{
    // I/O nodes stay put. Select All inside a Group includes them.
    std::vector<NodeId> memberIds;
    for (const auto memberId : requestedIds)
    {
        const auto* member = graphModel.getNodeDescriptor (memberId);
        if (member == nullptr)
        {
            juce::Logger::writeToLog ("ProjectController::createGroup: unknown member node " + juce::String (memberId));
            return invalidNodeId;
        }

        const bool isGroupIO = member->kind == NodeKind::GroupInput || member->kind == NodeKind::GroupOutput;
        if (! isGroupIO && std::find (memberIds.begin(), memberIds.end(), memberId) == memberIds.end())
            memberIds.push_back (memberId);
    }

    if (memberIds.empty())
        return invalidNodeId;

    const NodeId parentGroupId = graphModel.getNodeDescriptor (memberIds.front())->parentGroupId;

    // Grouping reroutes a member's wires through the group boundary.
    for (const auto memberId : memberIds)
    {
        if (freezeLocksNodeOrContents (memberId))
            return invalidNodeId;

        if (graphModel.getNodeDescriptor (memberId)->parentGroupId != parentGroupId)
        {
            juce::Logger::writeToLog ("ProjectController::createGroup: members span more than one Group");
            return invalidNodeId;
        }
    }

    juce::Point<float> topLeft { std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
    float maxMemberX = std::numeric_limits<float>::lowest();

    for (const auto memberId : memberIds)
    {
        const auto* member = graphModel.getNodeDescriptor (memberId);
        topLeft.x = juce::jmin (topLeft.x, member->canvasPosition.x);
        topLeft.y = juce::jmin (topLeft.y, member->canvasPosition.y);
        maxMemberX = juce::jmax (maxMemberX, member->canvasPosition.x);
    }

    NodeDescriptor group;
    group.id = nextNodeId++;
    group.kind = NodeKind::Group;
    group.canvasPosition = topLeft;
    group.parentGroupId = parentGroupId;
    group.name = name.isEmpty() ? "Group" : name;

    // Exactly one of each, portless until added.
    NodeDescriptor input;
    input.id = nextNodeId++;
    input.kind = NodeKind::GroupInput;
    input.parentGroupId = group.id;
    input.canvasPosition = topLeft + juce::Point<float> { -160.0f, 0.0f };

    NodeDescriptor output;
    output.id = nextNodeId++;
    output.kind = NodeKind::GroupOutput;
    output.parentGroupId = group.id;
    // Past the RIGHTMOST member, not topLeft.
    output.canvasPosition = { maxMemberX + 320.0f, topLeft.y };

    // A mirror only reaches direct members, so drop them.
    // Must precede reparenting, while the old parent resolves.
    std::vector<GroupUnexpose> exposedMirrorsToRemove;
    for (const auto memberId : memberIds)
    {
        std::vector<uint32_t> exposedParamIds;
        for (const auto& p : graphModel.getNodeDescriptor (memberId)->params)
            if (p.exposedToGroup)
                exposedParamIds.push_back (p.id);

        for (const auto paramId : exposedParamIds)
            for (auto& removal : unexposeGroupParamChain (memberId, paramId))
                exposedMirrorsToRemove.push_back (std::move (removal));
    }

    graphModel.addNode (group);
    graphModel.addNode (input);
    graphModel.addNode (output);

    // Member Groups pass through; that's nesting.
    for (const auto memberId : memberIds)
        graphModel.setNodeParentGroup (memberId, group.id);

    projectState.addNode (group);   // opens the ONE transaction for this operation.
    projectState.appendNode (input);
    projectState.appendNode (output);

    for (const auto memberId : memberIds)
        projectState.setNodeParentGroup (memberId, group.id);

    persistGroupUnexposes (exposedMirrorsToRemove, false);

    // Rewrite crossing edges, else live but invisible.
    // Collected first: connect() mutates getAllEdges().
    const std::unordered_set<NodeId> memberSet (memberIds.begin(), memberIds.end());

    std::vector<Edge> crossingEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
    {
        const bool fromIsMember = memberSet.count (edge.fromNode) != 0;
        const bool toIsMember = memberSet.count (edge.toNode) != 0;
        if (fromIsMember != toIsMember)
            crossingEdges.push_back (edge);
    }

    std::map<std::pair<NodeId, PortId>, PortId> inputPortsBySource, outputPortsBySource;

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

        // Only Audio/Midi cross; Control is deliberately left.
        if (memberPortDesc == nullptr || memberPortDesc->kind == PortKind::Control)
            continue;

        // One port per source: a fan-out shares its port.
        const auto sourceKey = toIsMember ? std::pair { edge.fromNode, edge.fromPort }
                                          : std::pair { memberNode, memberPort };
        auto& portsBySource = toIsMember ? inputPortsBySource : outputPortsBySource;
        const auto existing = portsBySource.find (sourceKey);
        const bool reusesPort = existing != portsBySource.end();

        const NodeId ioNodeId = toIsMember ? input.id : output.id;
        const PortId newPortId = reusesPort ? existing->second
                                            : addGroupPortToTree (ioNodeId, memberPortDesc->kind, memberPortDesc->name, false);
        if (newPortId == 0)
            continue;

        portsBySource[sourceKey] = newPortId;

        graphModel.disconnect (edge.id);
        projectState.disconnectNoTransaction (edge.id);

        if (toIsMember)
        {
            // external -> Group, then GroupInput -> member.
            if (! reusesPort)
            {
                const auto boundaryEdgeId = graphModel.connect (edge.fromNode, edge.fromPort, group.id, newPortId);
                if (boundaryEdgeId != invalidEdgeId)
                    projectState.connectNoTransaction (boundaryEdgeId, edge.fromNode, edge.fromPort, group.id, newPortId);
            }

            const auto innerEdgeId = graphModel.connect (input.id, newPortId, memberNode, memberPort);
            if (innerEdgeId != invalidEdgeId)
                projectState.connectNoTransaction (innerEdgeId, input.id, newPortId, memberNode, memberPort);
        }
        else
        {
            // member -> GroupOutput, then Group -> external.
            if (! reusesPort)
            {
                const auto innerEdgeId = graphModel.connect (memberNode, memberPort, output.id, newPortId);
                if (innerEdgeId != invalidEdgeId)
                    projectState.connectNoTransaction (innerEdgeId, memberNode, memberPort, output.id, newPortId);
            }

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

    // The only path that promotes members, one level up.
    // Collected up front: mutation invalidates getAllNodes().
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

    // The inverse of createGroup: join each outer wire to its inner wire.
    NodeId inputId = invalidNodeId, outputId = invalidNodeId;
    for (const auto ioId : toRemove)
        (graphModel.getNodeDescriptor (ioId)->kind == NodeKind::GroupInput ? inputId : outputId) = ioId;

    struct Endpoint { NodeId node; PortId port; };
    struct Rewire { Endpoint from, to; float amount; bool unipolar; };

    const auto& allEdges = graphModel.getAllEdges();
    const auto boundaryEnds = [&allEdges, groupId] (PortId port, bool intoGroup)
    {
        std::vector<Endpoint> ends;
        for (const auto& [edgeId, e] : allEdges)
        {
            if (intoGroup && e.toNode == groupId && e.toPort == port)
                ends.push_back ({ e.fromNode, e.fromPort });
            else if (! intoGroup && e.fromNode == groupId && e.fromPort == port)
                ends.push_back ({ e.toNode, e.toPort });
        }
        return ends;
    };

    std::vector<Rewire> rewires;
    for (const auto& [edgeId, e] : allEdges)
    {
        const bool fromInput = inputId != invalidNodeId && e.fromNode == inputId;
        const bool toOutput = outputId != invalidNodeId && e.toNode == outputId;
        if (! fromInput && ! toOutput)
            continue;

        const auto sources = fromInput ? boundaryEnds (e.fromPort, true)
                                       : std::vector<Endpoint> { { e.fromNode, e.fromPort } };
        const auto targets = toOutput ? boundaryEnds (e.toPort, false)
                                      : std::vector<Endpoint> { { e.toNode, e.toPort } };

        for (const auto& from : sources)
            for (const auto& to : targets)
                rewires.push_back ({ from, to, e.amount, e.unipolar });
    }

    // Clear members' mirrors while `groupId` still resolves,
    // cascading outward. Persisted later, in one transaction.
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
    projectState.removeNode (groupId);   // opens the ONE transaction for this operation.

    // NoTransaction variants fold into the step above.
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

    for (const auto& r : rewires)
    {
        const auto edgeId = graphModel.connect (r.from.node, r.from.port, r.to.node, r.to.port);
        if (edgeId == invalidEdgeId)
            continue;

        if (r.amount != 0.0f || r.unipolar)
        {
            graphModel.setEdgeAmount (edgeId, r.amount);
            graphModel.setEdgeUnipolar (edgeId, r.unipolar);
        }

        projectState.connectNoTransaction (edgeId, r.from.node, r.from.port, r.to.node, r.to.port,
                                           r.amount, r.unipolar);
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

    // I/O port directions face members: GroupInput is Out.
    PortDescriptor ioPort { nextPortId, name, kind, isInput ? PortDirection::Out : PortDirection::In,
                            kind == PortKind::Audio ? 2 : 0 };

    auto ioPorts = ioDesc->ports;
    ioPorts.push_back (ioPort);
    graphModel.setNodePorts (ioNodeId, ioPorts, {});

    if (openTransaction)
        projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this operation.
    else
        projectState.setNodePortsNoTransaction (ioNodeId, ioPorts, {});

    // Mirrored on the Group, same id, opposite direction.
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

    const NodeId groupId = ioDesc->parentGroupId;
    const auto mirrorDirection = groupMirrorDirection (*ioDesc);

    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == ioNodeId || edge.toNode == ioNodeId || edge.fromNode == groupId || edge.toNode == groupId)
            affected.push_back (edgeId);

    std::vector<PortDescriptor> ioPorts;
    for (const auto& p : ioDesc->ports)
        if (p.id != portId)
            ioPorts.push_back (p);

    graphModel.setNodePorts (ioNodeId, ioPorts, {});
    projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this operation.

    const auto* groupDesc = graphModel.getNodeDescriptor (groupId);
    if (groupDesc != nullptr && groupDesc->kind == NodeKind::Group)
    {
        // Input and Output number ports separately, so ids repeat.
        std::vector<PortDescriptor> groupPorts;
        for (const auto& p : groupDesc->ports)
            if (p.id != portId || p.direction != mirrorDirection)
                groupPorts.push_back (p);

        graphModel.setNodePorts (groupId, groupPorts, {});
        projectState.setNodePortsNoTransaction (groupId, groupPorts, {});
    }

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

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
    projectState.setNodePorts (ioNodeId, ioPorts, {});   // opens the ONE transaction for this operation.

    const auto* groupDesc = graphModel.getNodeDescriptor (ioDesc->parentGroupId);
    if (groupDesc != nullptr && groupDesc->kind == NodeKind::Group)
    {
        const auto mirrorDirection = groupMirrorDirection (*ioDesc);
        auto groupPorts = groupDesc->ports;
        for (auto& p : groupPorts)
        {
            if (p.id == portId && p.direction == mirrorDirection)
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
