// Duplicating nodes and importing from other projects.
// Both share the path rebuilding captured nodes.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/PianoInputProcessor.h"
#include "../Nodes/MidiOutputProcessor.h"
#include "../Midi/MidiControllerHub.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace loom
{

NodeId ProjectController::duplicateNode (NodeId id, juce::Point<float> offset,
                                          double sampleRate, int blockSize)
{
    std::unordered_map<NodeId, NodeId> idMap;
    std::unordered_map<NodeId, NodeDescriptor> finalDescriptors;
    const NodeId newId = duplicateNodeNoTransaction (id, offset, sampleRate, blockSize, false, idMap,
                                                     finalDescriptors);
    if (newId == invalidNodeId)
        return invalidNodeId;

    // Rewire internal edges; only Groups have any.
    const auto newEdges = reconnectDuplicatedInternalEdges (idMap);

    // Mirror new nodes and edges as ONE undo step.
    mirrorDuplicatedNodesAndEdges (finalDescriptors, newEdges);
    return newId;
}

std::vector<NodeId> ProjectController::duplicateNodes (const std::vector<NodeId>& ids, juce::Point<float> offset,
                                                        double sampleRate, int blockSize,
                                                        std::optional<NodeId> targetParent)
{
    if (targetParent.value_or (invalidNodeId) != invalidNodeId)
    {
        const auto* parent = graphModel.getNodeDescriptor (*targetParent);
        if (parent == nullptr || parent->kind != NodeKind::Group)
            return {};

        for (const auto id : ids)
        {
            const auto inside = collectGroupDescendants (id);
            if (id == *targetParent || std::find (inside.begin(), inside.end(), *targetParent) != inside.end())
                return {};
        }
    }

    std::unordered_map<NodeId, NodeId> idMap;
    std::unordered_map<NodeId, NodeDescriptor> finalDescriptors;
    std::vector<NodeId> newIds;

    for (const auto id : ids)
    {
        // A Group holds exactly one of each I/O node.
        if (const auto* source = graphModel.getNodeDescriptor (id);
            targetParent.has_value() && source != nullptr
            && (source->kind == NodeKind::GroupInput || source->kind == NodeKind::GroupOutput))
            continue;

        const NodeId newId = duplicateNodeNoTransaction (id, offset, sampleRate, blockSize, false, idMap,
                                                         finalDescriptors);
        if (newId == invalidNodeId)
            continue;

        if (targetParent.has_value())
        {
            graphModel.setNodeParentGroup (newId, *targetParent);
            finalDescriptors.at (newId).parentGroupId = *targetParent;
        }

        newIds.push_back (newId);
    }

    const auto newEdges = reconnectDuplicatedInternalEdges (idMap);
    mirrorDuplicatedNodesAndEdges (finalDescriptors, newEdges);
    return newIds;
}

std::vector<NodeId> ProjectController::importNodesFromProject (const juce::File& projectFile,
                                                               const std::vector<NodeId>& sourceIds,
                                                               juce::Point<float> position, NodeId parentGroupId,
                                                               double sampleRate, int blockSize)
{
    // fromXmlString() migrates older saves; fromXml() wouldn't.
    ProjectState source;
    if (! projectFile.existsAsFile() || ! source.fromXmlString (projectFile.loadFileAsString()))
    {
        juce::Logger::writeToLog ("ProjectController::importNodesFromProject: missing or corrupt project file: "
                                  + projectFile.getFullPathName());
        return {};
    }

    std::unordered_map<NodeId, NodeDescriptor> sourceNodes;
    std::unordered_map<NodeId, std::vector<NodeId>> sourceMembers;
    std::unordered_map<NodeId, juce::ValueTree> nodeTrees;
    std::vector<juce::ValueTree> sourceEdges;

    for (const auto child : source.getTree())
    {
        if (child.hasType ("Node"))
        {
            auto desc = ProjectState::nodeDescriptorFromValueTree (child);
            sourceMembers[desc.parentGroupId].push_back (desc.id);
            nodeTrees[desc.id] = child;
            sourceNodes[desc.id] = std::move (desc);
        }
        else if (child.hasType ("Edge"))
        {
            sourceEdges.push_back (child);
        }
    }

    const auto isImportable = [&] (NodeId id)
    {
        const auto it = sourceNodes.find (id);
        return it != sourceNodes.end() && it->second.kind != NodeKind::GroupInput
               && it->second.kind != NodeKind::GroupOutput;
    };

    std::unordered_set<NodeId> wanted;
    for (const auto id : sourceIds)
        if (isImportable (id))
            wanted.insert (id);

    // Check all ancestors: picks inside picked Groups
    // aren't second copies.
    const auto hasWantedAncestor = [&] (NodeId id)
    {
        // Bounded: hand-edited files can hold parent loops.
        auto it = sourceNodes.find (sourceNodes.at (id).parentGroupId);
        for (size_t depth = 0; it != sourceNodes.end() && depth < sourceNodes.size(); ++depth)
        {
            if (wanted.count (it->first) != 0)
                return true;

            it = sourceNodes.find (it->second.parentGroupId);
        }

        return false;
    };

    std::vector<NodeId> topIds;
    std::unordered_set<NodeId> topSet;
    std::unordered_set<NodeId> captured;
    std::vector<NodeId> pending;
    for (const auto id : sourceIds)
    {
        if (wanted.count (id) == 0 || hasWantedAncestor (id) || ! topSet.insert (id).second)
            continue;

        topIds.push_back (id);
        pending.push_back (id);
    }

    if (topIds.empty())
        return {};

    while (! pending.empty())
    {
        const auto id = pending.back();
        pending.pop_back();
        if (! captured.insert (id).second)
            continue;

        if (const auto members = sourceMembers.find (id); members != sourceMembers.end())
            pending.insert (pending.end(), members->second.begin(), members->second.end());
    }

    std::vector<juce::ValueTree> nodeChildren;
    for (const auto id : captured)
        nodeChildren.push_back (nodeTrees.at (id));

    std::vector<juce::ValueTree> edgeChildren;
    for (const auto& child : sourceEdges)
    {
        const auto edge = ProjectState::edgeFromValueTree (child);
        if (captured.count (edge.fromNode) != 0 && captured.count (edge.toNode) != 0)
            edgeChildren.push_back (child);
    }

    auto topLeft = sourceNodes.at (topIds.front()).canvasPosition;
    for (const auto id : topIds)
    {
        const auto p = sourceNodes.at (id).canvasPosition;
        topLeft = { juce::jmin (topLeft.x, p.x), juce::jmin (topLeft.y, p.y) };
    }

    const auto idMap = restoreCapturedNodes (nodeChildren, edgeChildren, topSet, position - topLeft, parentGroupId,
                                             projectFile.getFullPathName(), sampleRate, blockSize);

    std::vector<NodeId> newIds;
    for (const auto id : topIds)
        if (const auto newId = idMap.at (id); graphModel.getNodeDescriptor (newId) != nullptr)
            newIds.push_back (newId);

    return newIds;
}

std::unordered_map<NodeId, NodeId> ProjectController::restoreCapturedNodes (
    const std::vector<juce::ValueTree>& nodeChildren, const std::vector<juce::ValueTree>& edgeChildren,
    const std::unordered_set<NodeId>& topOldIds, juce::Point<float> delta, NodeId parentGroupId,
    const juce::String& sourceName, double sampleRate, int blockSize)
{
    // 1. Mint a fresh NodeId per captured node.
    std::unordered_map<NodeId, NodeId> idMap;
    for (const auto& child : nodeChildren)
        idMap[static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id", 0)))] = nextNodeId++;

    // 2. Materialize every node under its new id.
    bool transactionOpen = false;

    for (const auto& child : nodeChildren)
    {
        const auto oldId = static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id", 0)));
        NodeDescriptor copy = ProjectState::nodeDescriptorFromValueTree (child);

        const auto newId = idMap.at (oldId);
        copy.id = newId;
        copy.clearFreeze();
        copy.canvasPosition += delta;

        // Restored nodes start outside the Overview.
        copy.inOverview = false;
        copy.overviewPosition = {};

        if (topOldIds.count (oldId) != 0)
        {
            // Top nodes take the caller's parent.
            copy.parentGroupId = parentGroupId;

            // Strip flags pointing at mirrors left behind.
            for (auto& param : copy.params)
                param.exposedToGroup = false;
        }
        else
        {
            // Resolve defensively: files are hand-editable.
            const auto parentIt = idMap.find (copy.parentGroupId);
            copy.parentGroupId = parentIt != idMap.end() ? parentIt->second : invalidNodeId;
        }

        // Also remap groupExposedFromNode inside params.
        for (auto& param : copy.params)
            if (param.groupExposedFromNode.has_value())
            {
                const auto exposedIt = idMap.find (*param.groupExposedFromNode);
                if (exposedIt != idMap.end())
                    param.groupExposedFromNode = exposedIt->second;
            }

        if (copy.kind == NodeKind::PluginInstance && copy.pluginIdentifier.isNotEmpty())
        {
            // Saved: the re-mirror below would reset it to root.
            const auto resolvedParentGroupId = copy.parentGroupId;

            const auto loadResult = loadPluginInto (newId, copy.canvasPosition, copy.pluginIdentifier, copy.sandboxed,
                                                    sampleRate, blockSize);
            if (loadResult.id == invalidNodeId)
            {
                // Not fatal; its edges just fail to reconnect.
                juce::Logger::writeToLog ("ProjectController::restoreCapturedNodes: failed to load plugin for "
                                          "captured member " + juce::String (oldId) + " from "
                                          + sourceName + ": " + loadResult.error);
                continue;
            }

            auto* liveCopy = graphModel.getLiveProcessor (newId);
            if (copy.pluginState.getSize() > 0 && liveCopy != nullptr)
                liveCopy->setStateInformation (copy.pluginState.getData(), (int) copy.pluginState.getSize());

            for (const auto& bus : copy.pluginInputBuses)
                if (bus.enabled && ! setPluginBusEnabled (newId, bus.busIndex, true))
                    juce::Logger::writeToLog ("ProjectController::restoreCapturedNodes: failed to re-enable bus "
                                              + juce::String (bus.busIndex) + " on captured member " + juce::String (newId));

            // Restore cached param values onto the live plugin.
            for (const auto& p : copy.params)
            {
                graphModel.setParamExposed (newId, p.id, p.exposed);
                if (liveCopy != nullptr)
                    if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                        graphModel.setParam (newId, p.id, liveParam->getValue());
            }

            const auto capturedPluginState = copy.pluginState;
            const auto capturedName = copy.name;
            copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the capture.
            copy.pluginState = capturedPluginState;
            copy.name = capturedName;
            copy.parentGroupId = resolvedParentGroupId;
            graphModel.setNodeParentGroup (newId, resolvedParentGroupId);
        }
        else
        {
            graphModel.addNode (copy);   // re-applies params and notes generically.
            rehydrateRestoredNode (copy, sourceName);
            copy = *graphModel.getNodeDescriptor (newId);
        }

        if (! transactionOpen)
        {
            projectState.addNode (copy);
            transactionOpen = true;
        }
        else
        {
            projectState.appendNode (copy);
        }
    }

    // 3. Reconnect edges; only node ids are remapped.
    for (const auto& child : edgeChildren)
    {
        const auto edge = ProjectState::edgeFromValueTree (child);
        const auto fromIt = idMap.find (edge.fromNode);
        const auto toIt = idMap.find (edge.toNode);
        if (fromIt == idMap.end() || toIt == idMap.end())
            continue;

        const auto newEdgeId = graphModel.connect (fromIt->second, edge.fromPort, toIt->second, edge.toPort);
        if (newEdgeId == invalidEdgeId)
            continue;

    // connect() starts at 0; reapply depth and polarity.
        graphModel.setEdgeAmount (newEdgeId, edge.amount);
        graphModel.setEdgeUnipolar (newEdgeId, edge.unipolar);

        projectState.connectNoTransaction (newEdgeId, fromIt->second, edge.fromPort, toIt->second, edge.toPort,
                                           edge.amount, edge.unipolar);
    }

    return idMap;
}

void ProjectController::rehydrateRestoredNode (const NodeDescriptor& desc, const juce::String& sourceName)
{
    if (nodeKindHoldsSample (desc.kind) && desc.samplePath.isNotEmpty())
    {
        // Live only; loadSample() would open its own undo step.
        if (! loadSampleLive (desc.id, juce::File (desc.samplePath)))
            juce::Logger::writeToLog ("ProjectController::rehydrateRestoredNode: failed to reload sample for node "
                                      + juce::String (desc.id) + " from " + sourceName + ": " + lastSampleError);
    }
    else if (desc.kind == NodeKind::DrumKit)
    {
        pushDrumKitLive (desc.id);
    }
    else if (desc.kind == NodeKind::AudioLoop)
    {
        // Must precede the edge pass, which needs buses.
        graphModel.reconcileAudioLoopTrackBuses (desc.id);

        if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (desc.id)))
            audioLoop->setTracks (resolveAudioLoopTracks (desc.audioLoopTracks), desc.audioLoopLengthBeats);
    }
    else if (desc.kind == NodeKind::Resampler)
    {
        // The Section param's range follows only this call.
        graphModel.setResamplerSections (desc.id, desc.resamplerSections, desc.resamplerSelectedSection);

        if (desc.resamplerSelectedSection >= 0 && desc.resamplerSelectedSection < (int) desc.resamplerSections.size())
            decodeAndPublishResamplerSection (desc.id, desc.resamplerSelectedSection);
    }
    else
    {
        openLiveMidiDevice (desc.id, desc);
    }
}

void ProjectController::openLiveMidiDevice (NodeId id, const NodeDescriptor& desc)
{
    // Devices open only from the message thread, here.
    if (desc.kind == NodeKind::PianoInput && desc.midiInputDeviceId.isNotEmpty())
    {
        if (auto* p = dynamic_cast<PianoInputProcessor*> (graphModel.getLiveProcessor (id)))
            p->setDevice (desc.midiInputDeviceId);
    }
    else if (desc.kind == NodeKind::MidiOutput && desc.midiOutputDeviceId.isNotEmpty())
    {
        if (auto* p = dynamic_cast<MidiOutputProcessor*> (graphModel.getLiveProcessor (id)))
            p->setDevice (desc.midiOutputDeviceId);
    }
}

void ProjectController::mirrorDuplicatedNodesAndEdges (const std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors,
                                                        const std::vector<Edge>& newEdges)
{
    bool transactionOpen = false;
    for (const auto& [newId, desc] : finalDescriptors)
    {
        if (! transactionOpen)
        {
            projectState.addNode (desc);
            transactionOpen = true;
        }
        else
        {
            projectState.appendNode (desc);
        }
    }

    for (const auto& edge : newEdges)
        projectState.connectNoTransaction (edge.id, edge.fromNode, edge.fromPort, edge.toNode, edge.toPort,
                                            edge.amount, edge.unipolar);
}

std::vector<Edge> ProjectController::reconnectDuplicatedInternalEdges (const std::unordered_map<NodeId, NodeId>& idMap)
{
    // Snapshot: connect() mutates the map being walked.
    std::vector<Edge> internalEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (idMap.count (edge.fromNode) != 0 && idMap.count (edge.toNode) != 0)
            internalEdges.push_back (edge);

    std::vector<Edge> newEdges;
    for (const auto& edge : internalEdges)
    {
        const NodeId newFrom = idMap.at (edge.fromNode);
        const NodeId newTo = idMap.at (edge.toNode);

        const auto newEdgeId = graphModel.connect (newFrom, edge.fromPort, newTo, edge.toPort);
        if (newEdgeId == invalidEdgeId)
            continue;

        // Unconditional: connect() may start above 0.
        graphModel.setEdgeAmount (newEdgeId, edge.amount);
        if (edge.unipolar)
            graphModel.setEdgeUnipolar (newEdgeId, edge.unipolar);

        Edge newEdge;
        newEdge.id = newEdgeId;
        newEdge.fromNode = newFrom; newEdge.fromPort = edge.fromPort;
        newEdge.toNode = newTo;     newEdge.toPort = edge.toPort;
        newEdge.amount = edge.amount;
        newEdge.unipolar = edge.unipolar;
        newEdges.push_back (newEdge);
    }

    return newEdges;
}

NodeId ProjectController::duplicateNodeNoTransaction (NodeId id, juce::Point<float> offset, double sampleRate,
                                                       int blockSize, bool keepGroupExposure,
                                                       std::unordered_map<NodeId, NodeId>& idMap,
                                                       std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors)
{
    const auto* source = graphModel.getNodeDescriptor (id);
    if (source == nullptr)
        return invalidNodeId;

    NodeDescriptor copy = *source;
    const NodeId newId = nextNodeId++;
    copy.id = newId;
    copy.clearFreeze();
    copy.canvasPosition += offset;

    // Duplicates start outside the Overview.
    copy.inOverview = false;
    copy.overviewPosition = {};

    // Top copies get no mirror on their parent.
    if (! keepGroupExposure)
        for (auto& param : copy.params)
            param.exposedToGroup = false;

    idMap[id] = newId;

    if (copy.kind == NodeKind::PluginInstance && copy.pluginIdentifier.isNotEmpty())
    {
        // pluginState is usually stale; capture live state.
        juce::MemoryBlock capturedState;
        if (auto* liveSource = graphModel.getLiveProcessor (id))
            liveSource->getStateInformation (capturedState);

        const auto result = loadPluginInto (newId, copy.canvasPosition, copy.pluginIdentifier,
                                            copy.sandboxed, sampleRate, blockSize);
        if (result.id == invalidNodeId)
        {
            juce::Logger::writeToLog ("ProjectController::duplicateNode: failed to reload plugin for node "
                                      + juce::String (id) + ": " + result.error);
            return invalidNodeId;
        }

        auto* liveCopy = graphModel.getLiveProcessor (newId);
        if (capturedState.getSize() > 0 && liveCopy != nullptr)
            liveCopy->setStateInformation (capturedState.getData(), (int) capturedState.getSize());

        // Use the live-safe bus API; already attached.
        for (const auto& bus : copy.pluginInputBuses)
            if (bus.enabled && ! setPluginBusEnabled (newId, bus.busIndex, true))
                juce::Logger::writeToLog ("ProjectController::duplicateNode: failed to re-enable bus "
                                          + juce::String (bus.busIndex) + " on duplicate node " + juce::String (newId));

        // Read values FROM the restored plugin, not `copy`.
        // Cached values may be stale and would overwrite state.
        // `exposed` has no live equivalent, so it's copied.
        for (const auto& p : copy.params)
        {
            graphModel.setParamExposed (newId, p.id, p.exposed);
            if (liveCopy != nullptr)
                if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                    graphModel.setParam (newId, p.id, liveParam->getValue());
        }

        const auto sourceParams = copy.params;
        copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the input.
        copy.pluginState = capturedState;               // else undo reverts the patch.
                                                         // else undo or reload reverts
                                                         // to the plugin's default.

        // loadPluginInto() reset the group; restore it.
        copy.parentGroupId = source->parentGroupId;
        graphModel.setNodeParentGroup (newId, source->parentGroupId);

        // A fresh plugin load carries no exposure flags.
        bool exposed = false;
        for (auto& param : copy.params)
            for (const auto& old : sourceParams)
                if (old.id == param.id && old.exposedToGroup)
                    param.exposedToGroup = exposed = true;
        if (exposed)
            graphModel.addNode (copy);
    }
    else
    {
        graphModel.addNode (copy);   // addLiveNode re-applies params and notes.

        // Live only; the caller writes the tree once.
        rehydrateRestoredNode (copy, "node " + juce::String (id));

        copy = *graphModel.getNodeDescriptor (newId);
    }

    // Record the FINAL copy, keeping captured plugin state.
    finalDescriptors[newId] = copy;

    // Groups are shells, so deep-copy their members.
    // All ids land in the shared `idMap`.
    // Members keep positions; only the shell is offset.
    if (copy.kind == NodeKind::Group)
    {
        std::vector<NodeId> memberIds;
        for (const auto& [memberId, memberDesc] : graphModel.getAllNodes())
            if (memberDesc.parentGroupId == id)
                memberIds.push_back (memberId);

        std::unordered_map<NodeId, NodeId> memberCopies;
        for (const auto memberId : memberIds)
        {
            const NodeId newMemberId = duplicateNodeNoTransaction (memberId, {}, sampleRate, blockSize,
                                                                    true, idMap, finalDescriptors);
            if (newMemberId != invalidNodeId)
            {
                memberCopies[memberId] = newMemberId;
                graphModel.setNodeParentGroup (newMemberId, newId);

                // Patch the parent id the recursion couldn't know.
                if (auto it = finalDescriptors.find (newMemberId); it != finalDescriptors.end())
                    it->second.parentGroupId = newId;
            }
        }

        // Mirrors must drive the copied members.
        auto& group = finalDescriptors.at (newId);
        for (auto& param : group.params)
            if (param.groupExposedFromNode.has_value())
                if (const auto it = memberCopies.find (*param.groupExposedFromNode); it != memberCopies.end())
                    param.groupExposedFromNode = it->second;
        graphModel.addNode (group);
    }

    return newId;
}

} // namespace loom
