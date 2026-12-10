#include "GraphStateSerialization.h"

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"

namespace loom::graphwire
{

juce::String portKindToString (PortKind k)
{
    switch (k)
    {
        case PortKind::Audio:   return "audio";
        case PortKind::Midi:    return "midi";
        case PortKind::Control: return "control";
    }
    return "audio";
}

namespace
{
    juce::String portDirectionToString (PortDirection d)
    {
        return d == PortDirection::In ? "in" : "out";
    }
}

juce::var nodeDescriptorToVar (const ProjectController& controller, const NodeDescriptor& d)
{
    const auto& model = controller.getGraphModel();
    return nodeDescriptorToVar (d, controller.hasPluginCrashed (d.id),
                                [&model, id = d.id] (uint32_t paramId) { return model.isAutomationTarget (id, paramId); });
}

juce::var nodeDescriptorToVar (const NodeDescriptor& d, bool crashed, const std::function<bool (uint32_t)>& keep)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("id", static_cast<int64_t> (d.id));
    obj->setProperty ("kind", nodeKindWireName (d.kind));
    obj->setProperty ("x", static_cast<double> (d.canvasPosition.x));
    obj->setProperty ("y", static_cast<double> (d.canvasPosition.y));

    // Every node has a scope, see parentGroupId.
    obj->setProperty ("parentGroupId", static_cast<int64_t> (d.parentGroupId));

    // Only sent when non-empty, matching persistence.
    if (d.name.isNotEmpty())
        obj->setProperty ("name", d.name);

    // Same contract as `name`. Absent means no override.
    if (d.nodeColor.isNotEmpty())
        obj->setProperty ("nodeColor", d.nodeColor);

    // Same only-when-non-empty contract.
    if (d.editorView.isNotEmpty())
        obj->setProperty ("editorView", d.editorView);

    // Only sent when frozen. startBar is 1-based here.
    if (d.isFrozen())
    {
        obj->setProperty ("frozenBy", static_cast<int64_t> (d.frozenBy));
        if (d.isFreezeTarget())
        {
            auto* freeze = new juce::DynamicObject();
            freeze->setProperty ("startBar", d.freezeStartBar + 1);
            freeze->setProperty ("bars", d.freezeBars);
            freeze->setProperty ("fileName", juce::File (d.freezeFile).getFileName());
            freeze->setProperty ("missing", ! juce::File (d.freezeFile).existsAsFile());
            obj->setProperty ("freeze", juce::var (freeze));
        }
    }

    // Overview fields only when in Overview.
    if (d.inOverview)
    {
        obj->setProperty ("inOverview", true);
        obj->setProperty ("overviewX", static_cast<double> (d.overviewPosition.x));
        obj->setProperty ("overviewY", static_cast<double> (d.overviewPosition.y));
    }

    // Kind-specific fields, see NodeKindTraits.
    if (const auto write = nodeKindTraits (d.kind).writeBridgeState)
        write (d, *obj, crashed);

    juce::Array<juce::var> ports;
    for (const auto& p : d.ports)
    {
        auto* portObj = new juce::DynamicObject();
        portObj->setProperty ("id", static_cast<int> (p.id));
        portObj->setProperty ("name", p.name);
        portObj->setProperty ("kind", portKindToString (p.kind));
        portObj->setProperty ("direction", portDirectionToString (p.direction));
        portObj->setProperty ("channels", p.channels);
        // Knob.tsx's modulation ring needs the source range.
        if (p.kind == PortKind::Control && p.direction == PortDirection::Out)
        {
            portObj->setProperty ("controlRangeMin", static_cast<double> (p.controlRangeMin));
            portObj->setProperty ("controlRangeMax", static_cast<double> (p.controlRangeMax));
        }
        ports.add (juce::var (portObj));
    }
    obj->setProperty ("ports", ports);

    // Plugins carry hundreds of params. The rest come from getPluginParamList.
    const bool isPlugin = d.kind == NodeKind::PluginInstance;
    if (isPlugin)
        obj->setProperty ("paramCount", static_cast<int> (d.params.size()));

    juce::Array<juce::var> params;
    for (const auto& p : d.params)
    {
        if (isPlugin && ! p.exposed && ! p.mappedControlPort.has_value() && ! p.exposedToGroup
            && ! (keep && keep (p.id)))
            continue;

        auto* paramObj = new juce::DynamicObject();
        paramObj->setProperty ("id", static_cast<int> (p.id));
        paramObj->setProperty ("name", p.name);
        paramObj->setProperty ("value", static_cast<double> (p.defaultValue));
        paramObj->setProperty ("resetValue", static_cast<double> (p.resetValue));
        paramObj->setProperty ("rangeStart", static_cast<double> (p.range.getStart()));
        paramObj->setProperty ("rangeEnd", static_cast<double> (p.range.getEnd()));
        paramObj->setProperty ("exposed", p.exposed);
        paramObj->setProperty ("stepped", p.stepped);
        paramObj->setProperty ("logarithmic", p.logarithmic);
        if (nodeKindParamAffectsLatency (d.kind, p.id))
            paramObj->setProperty ("affectsLatency", true);
        if (! p.optionLabels.isEmpty())
        {
            juce::Array<juce::var> options;
            for (const auto& label : p.optionLabels)
                options.add (label);
            paramObj->setProperty ("options", options);
        }

        // Absent when unmapped; types.ts declares it optional.
        if (p.mappedControlPort.has_value())
            paramObj->setProperty ("mappedControlPort", static_cast<int> (*p.mappedControlPort));

        // Node grouping
        paramObj->setProperty ("exposedToGroup", p.exposedToGroup);
        if (p.groupExposedFromNode.has_value())
        {
            paramObj->setProperty ("groupExposedFromNode", static_cast<int64_t> (*p.groupExposedFromNode));
            paramObj->setProperty ("groupExposedFromParam", static_cast<int> (*p.groupExposedFromParam));
        }

        params.add (juce::var (paramObj));
    }
    obj->setProperty ("params", params);

    return juce::var (obj);
}

juce::String nodeKindName (NodeKind kind)
{
    return nodeKindWireName (kind);
}

juce::var edgeToVar (const Edge& e)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("id", static_cast<int64_t> (e.id));
    obj->setProperty ("fromNode", static_cast<int64_t> (e.fromNode));
    obj->setProperty ("fromPort", static_cast<int> (e.fromPort));
    obj->setProperty ("toNode", static_cast<int64_t> (e.toNode));
    obj->setProperty ("toPort", static_cast<int> (e.toPort));
    obj->setProperty ("amount", static_cast<double> (e.amount));
    obj->setProperty ("unipolar", e.unipolar);
    return juce::var (obj);
}

juce::var graphStateToVar (const ProjectController& controller)
{
    auto* state = new juce::DynamicObject();

    juce::var nodes { juce::Array<juce::var>{} };
    for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        nodes.append (nodeDescriptorToVar (controller, desc));

    juce::var edges { juce::Array<juce::var>{} };
    for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
        edges.append (edgeToVar (edge));

    state->setProperty ("nodes", nodes);
    state->setProperty ("edges", edges);
    state->setProperty ("canUndo", controller.canUndo());
    state->setProperty ("canRedo", controller.canRedo());
    state->setProperty ("tempo", controller.getTempo());   // M10
    state->setProperty ("isPlaying", controller.isPlaying());

    return juce::var (state);
}

TopologySnapshot snapshotTopology (const ProjectController& controller)
{
    TopologySnapshot snap;
    const auto& graphModel = controller.getGraphModel();
    for (const auto& [id, desc] : graphModel.getAllNodes())
        snap.nodeParents[id] = desc.parentGroupId;
    for (const auto& [id, edge] : graphModel.getAllEdges())
        snap.edgeIds.insert (id);
    return snap;
}

juce::var topologyDeltaToVar (const ProjectController& controller, const TopologySnapshot& before,
                              const std::vector<NodeId>& updatedNodeIds, const std::vector<EdgeId>& updatedEdgeIds)
{
    const auto& graphModel = controller.getGraphModel();

    juce::var addedNodes { juce::Array<juce::var>{} };
    juce::var reparented { juce::Array<juce::var>{} };
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        const auto it = before.nodeParents.find (id);
        if (it == before.nodeParents.end())
        {
            addedNodes.append (nodeDescriptorToVar (controller, desc));
        }
        else if (it->second != desc.parentGroupId)
        {
            auto* r = new juce::DynamicObject();
            r->setProperty ("id", static_cast<int64_t> (id));
            r->setProperty ("parentGroupId", static_cast<int64_t> (desc.parentGroupId));
            reparented.append (juce::var (r));
        }
    }

    juce::var removedNodeIds { juce::Array<juce::var>{} };
    for (const auto& [id, parentGroupId] : before.nodeParents)
        if (graphModel.getNodeDescriptor (id) == nullptr)
            removedNodeIds.append (juce::var (static_cast<int64_t> (id)));

    juce::var addedEdges { juce::Array<juce::var>{} };
    for (const auto& [id, edge] : graphModel.getAllEdges())
        if (before.edgeIds.count (id) == 0)
            addedEdges.append (edgeToVar (edge));

    juce::var removedEdgeIds { juce::Array<juce::var>{} };
    for (const auto id : before.edgeIds)
        if (graphModel.getEdge (id) == nullptr)
            removedEdgeIds.append (juce::var (static_cast<int64_t> (id)));

    std::unordered_set<EdgeId> replacedSeen;
    for (const auto id : updatedEdgeIds)
    {
        const auto* edge = graphModel.getEdge (id);
        if (edge == nullptr || before.edgeIds.count (id) == 0 || ! replacedSeen.insert (id).second)
            continue;
        removedEdgeIds.append (juce::var (static_cast<int64_t> (id)));
        addedEdges.append (edgeToVar (*edge));
    }

    // Survivors only. Added nodes are in addedNodes.
    // Removed ones have nothing to send.
    juce::var updatedNodes { juce::Array<juce::var>{} };
    std::unordered_set<NodeId> updatedSeen;
    for (const auto id : updatedNodeIds)
    {
        if (before.nodeParents.count (id) == 0 || ! updatedSeen.insert (id).second)
            continue;
        if (const auto* desc = graphModel.getNodeDescriptor (id))
            updatedNodes.append (nodeDescriptorToVar (controller, *desc));
    }

    auto* result = new juce::DynamicObject();
    result->setProperty ("addedNodes", addedNodes);
    result->setProperty ("updatedNodes", updatedNodes);
    result->setProperty ("addedEdges", addedEdges);
    result->setProperty ("removedNodeIds", removedNodeIds);
    result->setProperty ("removedEdgeIds", removedEdgeIds);
    result->setProperty ("reparented", reparented);
    result->setProperty ("canUndo", controller.canUndo());
    result->setProperty ("canRedo", controller.canRedo());
    result->setProperty ("tempo", controller.getTempo());
    result->setProperty ("isPlaying", controller.isPlaying());
    return juce::var (result);
}

std::vector<NodeId> ancestorGroupIds (const ProjectController& controller, NodeId id)
{
    std::vector<NodeId> ids;
    const auto& graphModel = controller.getGraphModel();
    const auto* desc = graphModel.getNodeDescriptor (id);
    // Bounded, so corrupt parent cycles can't spin.
    const auto maxDepth = graphModel.getAllNodes().size();
    while (desc != nullptr && desc->parentGroupId != invalidNodeId && ids.size() < maxDepth)
    {
        ids.push_back (desc->parentGroupId);
        desc = graphModel.getNodeDescriptor (desc->parentGroupId);
    }
    return ids;
}

std::vector<PortId> portIdsOf (const ProjectController& controller, NodeId id)
{
    std::vector<PortId> ids;
    if (const auto* desc = controller.getGraphModel().getNodeDescriptor (id))
        for (const auto& port : desc->ports)
            ids.push_back (port.id);
    return ids;
}

void addNewPortId (juce::var& patch, const ProjectController& controller, NodeId id, const std::vector<PortId>& before)
{
    auto* obj = patch.getDynamicObject();
    if (obj == nullptr)
        return;

    std::optional<PortId> lowest;
    for (const auto portId : portIdsOf (controller, id))
        if (std::find (before.begin(), before.end(), portId) == before.end() && (! lowest || portId < *lowest))
            lowest = portId;
    if (lowest)
        obj->setProperty ("newPortId", static_cast<int> (*lowest));
}

juce::var nodePatchToVar (const ProjectController& controller, NodeId id, const TopologySnapshot& before,
                          const std::vector<NodeId>& extraNodeIds)
{
    const auto& graphModel = controller.getGraphModel();
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return juce::var (false);

    std::unordered_set<NodeId> patched { id };
    juce::var extraNodes { juce::Array<juce::var>{} };
    for (const auto extraId : extraNodeIds)
    {
        if (extraId == id || ! patched.insert (extraId).second)
            continue;
        if (const auto* extra = graphModel.getNodeDescriptor (extraId))
            extraNodes.append (nodeDescriptorToVar (controller, *extra));
    }

    // No param walk, cheap even on huge graphs.
    juce::var edges { juce::Array<juce::var>{} };
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (patched.count (edge.fromNode) != 0 || patched.count (edge.toNode) != 0)
            edges.append (edgeToVar (edge));

    juce::var removedEdgeIds { juce::Array<juce::var>{} };
    for (const auto edgeId : before.edgeIds)
        if (graphModel.getEdge (edgeId) == nullptr)
            removedEdgeIds.append (juce::var (static_cast<int64_t> (edgeId)));

    auto* result = new juce::DynamicObject();
    result->setProperty ("node", nodeDescriptorToVar (controller, *desc));
    result->setProperty ("extraNodes", extraNodes);
    result->setProperty ("edges", edges);
    result->setProperty ("removedEdgeIds", removedEdgeIds);
    result->setProperty ("canUndo", controller.canUndo());
    result->setProperty ("canRedo", controller.canRedo());
    result->setProperty ("tempo", controller.getTempo());
    result->setProperty ("isPlaying", controller.isPlaying());
    return juce::var (result);
}

} // namespace loom::graphwire
