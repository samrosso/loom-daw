// Duplicating nodes, importing nodes from another project, and the
// shared restore path both use to rebuild captured nodes.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/PianoInputProcessor.h"
#include "../Nodes/MidiOutputProcessor.h"
#include "../Midi/MidiControllerHub.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <unordered_map>
#include <unordered_set>

namespace loom
{

NodeId ProjectController::duplicateNode (NodeId id, juce::Point<float> offset,
                                          double sampleRate, int blockSize)
{
    std::unordered_map<NodeId, NodeId> idMap;
    std::unordered_map<NodeId, NodeDescriptor> finalDescriptors;
    const NodeId newId = duplicateNodeNoTransaction (id, offset, sampleRate, blockSize, idMap, finalDescriptors);
    if (newId == invalidNodeId)
        return invalidNodeId;

    // Re-create any edge whose both endpoints landed inside this single
    // duplicate operation — only possible when `id` was a Group (its
    // members can be wired to each other); a lone non-Group node has no
    // internal edges of its own. Shares duplicateNodes()'s own helper
    // rather than duplicating the walk-and-reconnect loop.
    const auto newEdges = reconnectDuplicatedInternalEdges (idMap);

    // Every fresh node minted above (the top-level duplicate, plus — for a
    // Group — every recursively duplicated member) only exists in
    // GraphModel so far; mirror all of them, and every reconnected internal
    // edge, into the tree as the ONE undo step for this whole operation —
    // same "one addNode() opens the transaction, everything else rides a
    // NoTransaction variant" shape createGroup() already established.
    mirrorDuplicatedNodesAndEdges (finalDescriptors, newEdges);
    return newId;
}

std::vector<NodeId> ProjectController::duplicateNodes (const std::vector<NodeId>& ids, juce::Point<float> offset,
                                                        double sampleRate, int blockSize)
{
    std::unordered_map<NodeId, NodeId> idMap;
    std::unordered_map<NodeId, NodeDescriptor> finalDescriptors;
    std::vector<NodeId> newIds;

    for (const auto id : ids)
    {
        const NodeId newId = duplicateNodeNoTransaction (id, offset, sampleRate, blockSize, idMap, finalDescriptors);
        if (newId != invalidNodeId)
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
    // A throwaway ProjectState rather than a bare ValueTree::fromXml():
    // fromXmlString() is what repairs and migrates an older save, and a node
    // imported from one must come out as current as one opened from it.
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

    // A node picked alongside the Group holding it is that Group's member,
    // not a second top-level copy: walk its ancestors, not just its parent,
    // so a pick nested several groups deep is caught too.
    const auto hasWantedAncestor = [&] (NodeId id)
    {
        // Bounded by the node count: a hand-edited file can hold a parent loop.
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
    // 1. First pass: mint one fresh NodeId per captured <Node> element,
    // covering every top node and every descendant (including nested
    // sub-groups) uniformly, so nothing from the source's ids survives.
    std::unordered_map<NodeId, NodeId> idMap;
    for (const auto& child : nodeChildren)
        idMap[static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id", 0)))] = nextNodeId++;

    // 2. Second pass: decode and materialize every captured node under its
    // fresh id.
    bool transactionOpen = false;

    for (const auto& child : nodeChildren)
    {
        const auto oldId = static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id", 0)));
        NodeDescriptor copy = ProjectState::nodeDescriptorFromValueTree (child);

        const auto newId = idMap.at (oldId);
        copy.id = newId;
        copy.clearFreeze();
        copy.canvasPosition += delta;

        // Overview panel: same "a restored node starts with no Overview
        // presence of its own" reasoning createNodeFromPreset applies -
        // every captured node, not just the top ones.
        copy.inOverview = false;
        copy.overviewPosition = {};

        if (topOldIds.count (oldId) != 0)
        {
            // Ignore whatever was captured - exactly like createNodeFromPreset()
            // already does for its one node.
            copy.parentGroupId = parentGroupId;

            // A flag pointing at a mirror on the parent left behind: see
            // saveGroupAsPreset()'s own strip of the same field. A group
            // preset file has it stripped already, a project file does not.
            for (auto& param : copy.params)
                param.exposedToGroup = false;
        }
        else
        {
            // Always present, since a captured node's parent is necessarily
            // also in the captured set - but resolved defensively (not
            // idMap.at()) rather than trusting a hand-editable file blindly.
            const auto parentIt = idMap.find (copy.parentGroupId);
            copy.parentGroupId = parentIt != idMap.end() ? parentIt->second : invalidNodeId;
        }

        // The one genuinely new gotcha versus the single-node preset path -
        // a groupExposedFromNode reference buried inside a decoded <Param>
        // child, not a top-level field. groupExposedFromParam is untouched:
        // port/param ids are scoped per-node and captured verbatim.
        for (auto& param : copy.params)
            if (param.groupExposedFromNode.has_value())
            {
                const auto exposedIt = idMap.find (*param.groupExposedFromNode);
                if (exposedIt != idMap.end())
                    param.groupExposedFromNode = exposedIt->second;
            }

        if (copy.kind == NodeKind::PluginInstance && copy.pluginIdentifier.isNotEmpty())
        {
            // Already resolved above (top-node override or idMap remap) -
            // saved off since the graphModel.getNodeDescriptor() re-mirror
            // below would otherwise clobber it with whatever loadPluginInto()
            // itself assigned (always invalidNodeId/root - it has no
            // grouping concept of its own).
            const auto resolvedParentGroupId = copy.parentGroupId;

            const auto loadResult = loadPluginInto (newId, copy.canvasPosition, copy.pluginIdentifier, copy.sandboxed,
                                                    sampleRate, blockSize);
            if (loadResult.id == invalidNodeId)
            {
                // Logged, not fatal to the rest of the capture. Any edge
                // that referenced this id in the third pass below simply
                // fails to reconnect (its new endpoint was never added to
                // the graph), same silent-drop outcome an unknown id
                // already gets there.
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

            // Same "restore the descriptor's own cached param values onto the
            // freshly (re)loaded live plugin" step createNodeFromPreset's
            // PluginInstance branch already uses.
            for (const auto& p : copy.params)
            {
                graphModel.setParamExposed (newId, p.id, p.exposed);
                if (liveCopy != nullptr)
                    if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                        graphModel.setParam (newId, p.id, liveParam->getValue());
            }

            const auto capturedPluginState = copy.pluginState;
            const auto capturedName = copy.name;
            copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the raw capture
            copy.pluginState = capturedPluginState;
            copy.name = capturedName;
            copy.parentGroupId = resolvedParentGroupId;
            graphModel.setNodeParentGroup (newId, resolvedParentGroupId);
        }
        else
        {
            graphModel.addNode (copy);   // already re-applies params/notes/etc. generically from the descriptor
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

    // 3. Third pass: reconnect every captured edge between the new ids -
    // port/param ids on each node are never remapped (scoped per-node,
    // captured verbatim), only the two endpoint node ids.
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

        // connect() always starts a fresh edge at amount=0/unipolar=false
        // (it has no amount/unipolar parameters of its own) - reapply the
        // captured modulation depth/polarity, harmless no-ops for a
        // non-Control edge (see GraphModel::setEdgeAmount/setEdgeUnipolar's
        // own port-kind guard).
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
        // Live-only: the caller's mirror is what writes this node, and a
        // loadSample() here would open an undo step of its own mid-restore.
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
        // Same two steps reloadLiveAudioLoopNodes() runs after a project
        // load: addNode() alone leaves the fresh processor with one track
        // bus and no clip data. Before the edge pass, which needs the buses.
        graphModel.reconcileAudioLoopTrackBuses (desc.id);

        if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (desc.id)))
            audioLoop->setTracks (resolveAudioLoopTracks (desc.audioLoopTracks), desc.audioLoopLengthBeats);
    }
    else if (desc.kind == NodeKind::Resampler)
    {
        // Same re-derivation reloadLiveResamplerNodes() explains: the Section
        // param's range only follows the list through this call.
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
    // A fresh processor opens nothing by itself: GraphModel::addNode copies
    // the device id into the descriptor but device lifecycle is message-
    // thread only, driven from here. A missing device stays desired and
    // reopens on hot-plug.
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
    // Snapshot first: graphModel.connect() below mutates the very map
    // getAllEdges() returns a reference into, same hazard createGroup()'s
    // own crossing-edge loop already guards against. Keyed off the OLD
    // (source-side) ids that are idMap's keys — the freshly connected
    // edges below land on NEW ids, which are never themselves keys in
    // idMap, so there's no risk of this snapshot also matching them.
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

        // Unconditional: connect() may start a cable above 0 (a Math
        // input), and the copy must keep the original's depth, 0 included.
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
                                                       int blockSize, std::unordered_map<NodeId, NodeId>& idMap,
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

    // Overview panel: a duplicate must not silently inherit its source's
    // Overview reference — it would land at the exact same overviewPosition,
    // exactly stacked on the original, and "referenced twice" isn't a
    // meaningful state. See the design spec's "Decisions" section.
    copy.inOverview = false;
    copy.overviewPosition = {};

    idMap[id] = newId;

    if (copy.kind == NodeKind::PluginInstance && copy.pluginIdentifier.isNotEmpty())
    {
        // NodeDescriptor::pluginState is normally empty on a live node (see
        // GraphTypes.h's own comment) - it's only ever populated right before
        // a save or right after a tree reload. Capture the source's REAL
        // current internal state directly, the same way saveProjectToFile()
        // does, rather than trusting the (almost always stale/empty) cached
        // field.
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

        // Bus re-enable must go through the public, already-live-safe API -
        // loadPluginInto() already attached this node to the graph, unlike
        // reloadLivePluginNodes()'s pre-attach Bus::enable() shortcut.
        for (const auto& bus : copy.pluginInputBuses)
            if (bus.enabled && ! setPluginBusEnabled (newId, bus.busIndex, true))
                juce::Logger::writeToLog ("ProjectController::duplicateNode: failed to re-enable bus "
                                          + juce::String (bus.busIndex) + " on duplicate node " + juce::String (newId));

        // Sync GraphModel's cached descriptor from the LIVE processor's own
        // (now state-restored) values - the same "read the live plugin's
        // value, push into the descriptor" direction syncPluginParams() uses.
        // Deliberately NOT pushing copy.params' own cached values here: those
        // come from the SOURCE's descriptor snapshot at the top of this
        // function, which is only as fresh as the last setParam()/
        // syncPluginParams() call - a value the source's own plugin GUI (or,
        // as here, a direct AudioProcessorParameter::setValueNotifyingHost()
        // call) just changed would still read the *old* cached value, and
        // pushing that here would silently overwrite what setStateInformation()
        // just correctly restored. `exposed` (macro-strip membership) has no
        // live-plugin equivalent at all, so that one genuinely does come from
        // the source's own descriptor.
        for (const auto& p : copy.params)
        {
            graphModel.setParamExposed (newId, p.id, p.exposed);
            if (liveCopy != nullptr)
                if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                    graphModel.setParam (newId, p.id, liveParam->getValue());
        }

        copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the raw input
        copy.pluginState = capturedState;               // persist the captured patch in the tree too -
                                                         // otherwise the duplicate sounds right immediately
                                                         // but reverts to the plugin's default state on the
                                                         // next undo/redo or save+reload

        // loadPluginInto() rebuilds the descriptor from scratch via
        // buildPluginDescriptor(), which has no notion of group membership -
        // that reset GraphModel's own live descriptor back to the project
        // root a moment ago (mirrored into `copy` by the line above). Restore
        // the source node's real group from `source`, same as the non-plugin
        // branch below gets for free by never rebuilding `copy` at all.
        copy.parentGroupId = source->parentGroupId;
        graphModel.setNodeParentGroup (newId, source->parentGroupId);
    }
    else
    {
        graphModel.addNode (copy);   // Gain/Pan/Mixer/Output/PianoRoll/Sampler/empty-Plugin - addLiveNode
                                      // already re-applies params/notes generically from the descriptor

        // Reuses the existing public method rather than duplicating its
        // decode-and-push body. Its own replaceNode() call does NOT no-op
        // here (an earlier comment claimed it did): newId isn't in the tree
        // yet, so that call APPENDS a mid-flight <Node> child for it, which
        // the mirror pass below would then have duplicated. ProjectState::
        // addNode/appendNode detach any existing child for the id first, so
        // exactly one survives — see detachNodeChildren()'s own comment for
        // what the duplicate used to cost (a silent crash on next open).
        if (nodeKindHoldsSample (copy.kind) && copy.samplePath.isNotEmpty()
            && ! loadSample (newId, juce::File (copy.samplePath)))
            juce::Logger::writeToLog ("ProjectController::duplicateNode: failed to reload sample for duplicate node "
                                      + juce::String (newId) + ": " + lastSampleError);

        // Drum Kit pads: same "addNode() alone leaves the processor empty"
        // reasoning as the Sampler just above, live-only since `copy`
        // already carries the pads into the tree.
        if (copy.kind == NodeKind::DrumKit)
            pushDrumKitLive (newId);

        // Resampler node design: same "live processor needs its audio
        // re-decoded, addNode() alone can't do that" reasoning as Sampler
        // just above - the duplicate's own resamplerSections/
        // resamplerSelectedSection already rode across in `copy`, but its
        // freshly-constructed ResamplerPlaybackProcessor has nothing
        // published until this call.
        if (copy.kind == NodeKind::Resampler && copy.resamplerSelectedSection >= 0
            && copy.resamplerSelectedSection < (int) copy.resamplerSections.size())
            decodeAndPublishResamplerSection (newId, copy.resamplerSelectedSection);

        // The duplicate opens the same hardware device on its own fresh
        // juce::MidiInput — graphModel.addNode() re-applied the descriptor's
        // midiInputDeviceId/Name field but has no way to open a real device
        // (that lifecycle is message-thread-only, driven from here). Mirrors
        // the Sampler re-decode just above; direct attach rather than
        // setPianoInputDevice(), since `copy` already carries the mirrored
        // id/name.
        openLiveMidiDevice (newId, copy);

        copy = *graphModel.getNodeDescriptor (newId);
    }

    // Recorded here (the FINAL `copy`, including the PluginInstance
    // branch's captured-pluginState patch-up above) rather than left for
    // the caller to re-derive via graphModel.getNodeDescriptor() - see this
    // method's own doc comment in ProjectController.h for why that would
    // silently lose the captured plugin state. A Group's own entry gets its
    // `parentGroupId` patched again below by the caller loop, once the new
    // group's id is known; every other kind's is already final here.
    finalDescriptors[newId] = copy;

    // A Group is a pure metadata shell with no live processor of its own
    // (see NodeKind::Group's own comment) — its "content" is entirely the
    // set of other nodes whose parentGroupId points at it, so duplicating
    // one is meaningless unless every member (including nested Group Input/
    // Output children and any nested sub-group, recursively) is duplicated
    // right alongside it and reparented onto the NEW group. Reuses this
    // same function for each member: a nested Group recurses again here,
    // and every id minted at any depth lands in the one shared `idMap`, so
    // the caller's internal-edge reconnect pass (which needs the full old-
    // id -> new-id set, not just this call's own top-level pair) sees them
    // all. No offset applied to members — the whole subtree should land
    // exactly `offset` away from the original, not each member individually
    // pushed by it, so members are duplicated at their existing relative
    // canvasPosition and only the group shell itself moved above.
    if (copy.kind == NodeKind::Group)
    {
        std::vector<NodeId> memberIds;
        for (const auto& [memberId, memberDesc] : graphModel.getAllNodes())
            if (memberDesc.parentGroupId == id)
                memberIds.push_back (memberId);

        for (const auto memberId : memberIds)
        {
            const NodeId newMemberId = duplicateNodeNoTransaction (memberId, {}, sampleRate, blockSize,
                                                                    idMap, finalDescriptors);
            if (newMemberId != invalidNodeId)
            {
                graphModel.setNodeParentGroup (newMemberId, newId);

                // The recursive call above already recorded this member's
                // finalDescriptors entry with its OLD parentGroupId (it has
                // no way to know the new group's id yet, minted by this
                // frame) - patch it here so what actually gets persisted
                // matches graphModel's own live state.
                if (auto it = finalDescriptors.find (newMemberId); it != finalDescriptors.end())
                    it->second.parentGroupId = newId;
            }
        }
    }

    return newId;
}

} // namespace loom
