// Subgraph freeze: GraphModel's half. The freeze set, its live source,
// suspension of frozen nodes and the freeze player/capture nodes.
// See ProjectControllerFreeze.cpp for the controller side.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/FeedbackDelayProcessor.h"
#include "../Nodes/ParameterizedNode.h"

#include <algorithm>
#include <optional>
#include <set>
#include <functional>
#include <unordered_set>

namespace loom
{
using namespace graphmodel_detail;


std::vector<NodeId> GraphModel::computeFreezeSet (NodeId target) const
{
    const auto targetIt = descriptors.find (target);
    if (targetIt == descriptors.end())
        return {};

    // A vertex is a node, except that a Group is two: its input side takes
    // the external edges into it and feeds its GroupInput, its output side
    // takes its GroupOutput and feeds the external edges out of it. One
    // vertex for both would make a group's inside look upstream of itself.
    enum Side : uint8_t { plain = 0, groupIn = 1, groupOut = 2 };
    using Vertex = std::pair<NodeId, Side>;

    const auto isGroup = [this] (NodeId id)
    {
        const auto it = descriptors.find (id);
        return it != descriptors.end() && it->second.kind == NodeKind::Group;
    };
    const auto entering = [&] (NodeId id) { return Vertex { id, isGroup (id) ? groupIn : plain }; };
    const auto leaving = [&] (NodeId id) { return Vertex { id, isGroup (id) ? groupOut : plain }; };

    const auto childrenOfKind = [this] (NodeId group, NodeKind kind)
    {
        std::vector<NodeId> out;
        for (const auto& [id, d] : descriptors)
            if (d.parentGroupId == group && d.kind == kind)
                out.push_back (id);
        return out;
    };

    const auto tunnelPeers = [this] (const NodeDescriptor& d, NodeKind peerKind)
    {
        std::vector<NodeId> out;
        for (const auto& [id, other] : descriptors)
            if (other.kind == peerKind && other.tunnelChannel == d.tunnelChannel)
                out.push_back (id);
        return out;
    };

    const auto producers = [&] (const Vertex& v)
    {
        std::vector<Vertex> out;
        const auto& d = descriptors.at (v.first);

        if (v.second == groupOut)
        {
            for (const auto child : childrenOfKind (v.first, NodeKind::GroupOutput))
                out.push_back ({ child, plain });
            return out;
        }

        for (const auto& [edgeId, e] : edges)
            if (e.toNode == v.first)
                out.push_back (leaving (e.fromNode));

        if (d.kind == NodeKind::GroupInput && d.parentGroupId != invalidNodeId)
            out.push_back ({ d.parentGroupId, groupIn });
        if (d.kind == NodeKind::TunnelOut)
            for (const auto peer : tunnelPeers (d, NodeKind::TunnelIn))
                out.push_back ({ peer, plain });
        return out;
    };

    const auto consumers = [&] (const Vertex& v)
    {
        std::vector<Vertex> out;
        const auto& d = descriptors.at (v.first);

        if (v.second == groupIn)
        {
            for (const auto child : childrenOfKind (v.first, NodeKind::GroupInput))
                out.push_back ({ child, plain });
            return out;
        }

        for (const auto& [edgeId, e] : edges)
            if (e.fromNode == v.first)
                out.push_back (entering (e.toNode));

        if (d.kind == NodeKind::GroupOutput && d.parentGroupId != invalidNodeId)
            out.push_back ({ d.parentGroupId, groupOut });
        if (d.kind == NodeKind::TunnelIn)
            for (const auto peer : tunnelPeers (d, NodeKind::TunnelOut))
                out.push_back ({ peer, plain });
        return out;
    };

    // Every vertex upstream of the target.
    const Vertex root = leaving (target);
    std::set<Vertex> upstream;
    std::vector<Vertex> stack { root };
    while (! stack.empty())
    {
        const auto v = stack.back();
        stack.pop_back();
        for (const auto& p : producers (v))
        {
            // An already frozen node is a finished render: it stays as it
            // is and its player feeds this one, so the walk stops there.
            if (descriptors.at (p.first).isFrozen())
                continue;
            if (p != root && upstream.insert (p).second)
                stack.push_back (p);
        }
    }

    // Grow the set from the target until no upstream vertex has every
    // consumer inside it.
    std::set<Vertex> frozen { root };
    for (bool grew = true; grew;)
    {
        grew = false;
        for (const auto& v : upstream)
        {
            if (frozen.count (v) > 0)
                continue;

            const auto users = consumers (v);
            const bool exclusive = ! users.empty()
                                   && std::all_of (users.begin(), users.end(),
                                                   [&frozen] (const Vertex& u) { return frozen.count (u) > 0; });
            if (exclusive)
            {
                frozen.insert (v);
                grew = true;
            }
        }
    }

    // A Group is a member when its output side is: the whole group feeds
    // only the set. Its input side alone only says its inside does.
    std::vector<NodeId> result { target };
    for (const auto& v : frozen)
        if (v.first != target && v.second != groupIn)
            result.push_back (v.first);
    return result;
}

std::optional<GraphModel::FreezeSource> GraphModel::getFreezeSource (NodeId target, bool requireLive) const
{
    const auto it = descriptors.find (target);
    if (it == descriptors.end())
        return std::nullopt;

    std::optional<FreezeSource> source;
    for (const auto& port : it->second.ports)
    {
        if (port.kind != PortKind::Audio || port.direction != PortDirection::Out)
            continue;

        const auto endpoint = resolveLiveEndpoint (target, port.id, PortDirection::Out);
        if (! endpoint.has_value())
            continue;

        const auto range = audioChannelRangeForPort (*endpoint->descriptor, endpoint->portId, endpoint->direction);
        if (! range.has_value() || range->count <= 0)
            continue;

        if (source.has_value() && source->graphId != endpoint->graphNodeId)
            return std::nullopt;

        if (! source.has_value())
            source = FreezeSource { endpoint->graphNodeId, 0 };
        source->numChannels = juce::jmax (source->numChannels, range->offset + range->count);
    }

    if (! source.has_value() || ! requireLive)
        return source;

    const auto* node = graph.getNodeForId (source->graphId);
    if (node == nullptr || node->getProcessor() == nullptr
        || node->getProcessor()->getTotalNumOutputChannels() < source->numChannels)
        return std::nullopt;

    return source;
}

int GraphModel::getFreezeSourceLatency (NodeId target) const
{
    const auto source = getFreezeSource (target);
    if (! source.has_value())
        return 0;

    // The render plan's own sum: a node's output latency is its slowest
    // input's plus its own. The graph is acyclic, so plain recursion ends.
    const auto connections = graph.getConnections();
    std::unordered_map<uint32_t, int> memo;

    std::function<int (juce::AudioProcessorGraph::NodeID)> latencyAt = [&] (juce::AudioProcessorGraph::NodeID id)
    {
        if (const auto found = memo.find (id.uid); found != memo.end())
            return found->second;

        memo[id.uid] = 0;   // guards a cycle the graph should never hold
        int inputLatency = 0;
        for (const auto& c : connections)
            if (c.destination.nodeID == id)
                inputLatency = juce::jmax (inputLatency, latencyAt (c.source.nodeID));

        const auto* node = graph.getNodeForId (id);
        const int own = node != nullptr && node->getProcessor() != nullptr ? node->getProcessor()->getLatencySamples() : 0;
        return memo[id.uid] = inputLatency + juce::jmax (0, own);
    };

    return latencyAt (source->graphId);
}

void GraphModel::rewireEdgesTouching (const std::unordered_set<NodeId>& nodeIds)
{
    if (nodeIds.empty())
        return;

    const auto renderBatch = batchLiveGraphChanges();
    std::vector<Edge> touching;
    for (const auto& [id, edge] : edges)
        if (nodeIds.count (edge.fromNode) != 0 || nodeIds.count (edge.toNode) != 0)
            touching.push_back (edge);

    for (const auto& edge : touching)
    {
        unwireLiveConnection (edge);
        wireLiveConnection (edge);
    }

    republishModulationRoutes();
}

std::vector<juce::AudioProcessorGraph::NodeID> GraphModel::getFreezeMidiSources (NodeId target) const
{
    std::vector<juce::AudioProcessorGraph::NodeID> sources;
    const auto* desc = getNodeDescriptor (target);
    if (desc == nullptr)
        return sources;

    for (const auto& port : desc->ports)
    {
        if (port.kind != PortKind::Midi || port.direction != PortDirection::Out)
            continue;

        const auto endpoint = resolveLiveEndpoint (target, port.id, PortDirection::Out);
        if (endpoint.has_value() && std::find (sources.begin(), sources.end(), endpoint->graphNodeId) == sources.end())
            sources.push_back (endpoint->graphNodeId);
    }

    return sources;
}

std::vector<SourceValueBlock*> GraphModel::getFreezeControlCells (NodeId target)
{
    std::vector<SourceValueBlock*> cells;
    const auto* desc = getNodeDescriptor (target);
    if (desc == nullptr)
        return cells;

    for (const auto& port : desc->ports)
    {
        if (port.kind != PortKind::Control || port.direction != PortDirection::Out)
            continue;

        const auto source = resolveModulationSource (target, port.id);
        cells.push_back (source.has_value() ? router.getOrCreateSourceValueCell (source->nodeId, source->portId) : nullptr);
    }

    return cells;
}

void GraphModel::refreshMaxPassLength()
{
    const bool any = std::any_of (descriptors.begin(), descriptors.end(),
                                  [] (const auto& entry) { return entry.second.kind == NodeKind::FeedbackDelay; });
    transport.setMaxPassLength (any ? FeedbackDelayState::loopDelaySamples : 0);
    refreshSubBlockFamilies();
}

std::vector<juce::AudioProcessor*> GraphModel::getHelperProcessors (NodeId id) const
{
    std::vector<juce::AudioProcessor*> helpers;
    const auto u = static_cast<uint32_t> (id);
    const auto capture = toFeedbackDelayCaptureGraphNodeId (id).uid;
    const auto playback = toResamplerPlaybackGraphNodeId (id).uid;

    for (const auto* node : graph.getNodes())
    {
        const auto uid = node->nodeID.uid;
        // Packed spaces, see toMidiSwitchInputGraphNodeId (bit 29, id << 4,
        // ScaleFit shares it) and toButtonMacroButtonGraphNodeId (bit 28,
        // id << 5).
        const bool packedInput = (uid & 0xE0000000u) == 0x20000000u && ((uid >> 4) & 0x1FFFFFFu) == (u & 0x1FFFFFFu);
        const bool packedButton = (uid & 0xF0000000u) == 0x10000000u && ((uid >> 5) & 0x7FFFFFu) == (u & 0x7FFFFFu);
        if (uid == capture || uid == playback || packedInput || packedButton)
            helpers.push_back (node->getProcessor());
    }
    return helpers;
}

void GraphModel::applyFrozenSuspension (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    const bool frozen = it->second.isFrozen();
    const auto apply = [frozen] (juce::AudioProcessor* processor)
    {
        if (processor != nullptr && processor->isSuspended() != frozen)
            processor->suspendProcessing (frozen);
    };

    apply (getLiveProcessor (id));
    // A frozen member's hidden halves are silent too: the freeze player
    // stands in for the whole set's output, so they would only burn CPU.
    for (auto* helper : getHelperProcessors (id))
        apply (helper);
}

void GraphModel::setNodeFrozenBy (NodeId id, NodeId frozenBy)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.frozenBy = frozenBy;
    if (frozenBy == invalidNodeId)
        setFreezeInfo (id, {}, 0.0, 0.0, 0, 0);

    // Coming back from a freeze: whatever the DSP held when it was suspended
    // (a reverb tail, a held voice) is long out of date. The renderer skips
    // a suspended processor, so resetting it here races nothing.
    if (frozenBy == invalidNodeId)
    {
        if (auto* processor = getLiveProcessor (id); processor != nullptr && processor->isSuspended())
            processor->reset();
        for (auto* helper : getHelperProcessors (id))
            if (helper->isSuspended())
                helper->reset();
    }

    applyFrozenSuspension (id);
}

void GraphModel::setFreezeInfo (NodeId target, const juce::String& file, double startBeats, double lengthBeats,
                                int startBar, int bars)
{
    const auto it = descriptors.find (target);
    if (it == descriptors.end())
        return;

    auto& d = it->second;
    d.freezeFile = file;
    d.freezeStartBeats = startBeats;
    d.freezeLengthBeats = lengthBeats;
    d.freezeStartBar = startBar;
    d.freezeBars = bars;
}

void GraphModel::dropFreezePlayer (NodeId target)
{
    for (auto it = freezePlayerSources.begin(); it != freezePlayerSources.end();)
    {
        if (it->second == target)
            it = freezePlayerSources.erase (it);
        else
            ++it;
    }

    graph.removeNode (toFreezePlayerGraphNodeId (target));
}

void GraphModel::setFreezePlayer (NodeId target, std::unique_ptr<juce::AudioProcessor> player)
{
    const auto renderBatch = batchLiveGraphChanges();
    if (descriptors.find (target) == descriptors.end())
        return;

    const auto source = getFreezeSource (target, false);

    std::vector<Edge> leavingEdges;
    for (const auto& [edgeId, edge] : edges)
        if (edge.fromNode == target)
            leavingEdges.push_back (edge);

    for (const auto& edge : leavingEdges)
        unwireLiveConnection (edge);

    dropFreezePlayer (target);

    if (player != nullptr && source.has_value())
    {
        player->setPlayHead (graph.getPlayHead());
        if (graph.addNode (std::move (player), toFreezePlayerGraphNodeId (target)) != nullptr)
        {
            freezePlayerSources[source->graphId.uid] = target;
            for (const auto midiSource : getFreezeMidiSources (target))
                freezePlayerSources[midiSource.uid] = target;
        }
    }

    for (const auto& edge : leavingEdges)
        wireLiveConnection (edge);
}

bool GraphModel::hasFreezePlayer (NodeId target) const
{
    return graph.getNodeForId (toFreezePlayerGraphNodeId (target)) != nullptr;
}

juce::AudioProcessorGraph::Node::Ptr GraphModel::addFreezeCapture (NodeId target, std::unique_ptr<juce::AudioProcessor> capture)
{
    const auto renderBatch = batchLiveGraphChanges();
    removeFreezeCapture();

    const auto source = getFreezeSource (target);
    if (! source.has_value() || capture == nullptr)
        return nullptr;

    capture->setPlayHead (graph.getPlayHead());
    auto node = graph.addNode (std::move (capture), freezeCaptureGraphNodeId());
    if (node == nullptr)
        return nullptr;

    for (int ch = 0; ch < source->numChannels; ++ch)
        graph.addConnection ({ { source->graphId, ch }, { freezeCaptureGraphNodeId(), ch } });

    for (const auto midiSource : getFreezeMidiSources (target))
        graph.addConnection ({ { midiSource, juce::AudioProcessorGraph::midiChannelIndex },
                               { freezeCaptureGraphNodeId(), juce::AudioProcessorGraph::midiChannelIndex } });
    return node;
}

void GraphModel::removeFreezeCapture()
{
    const auto renderBatch = batchLiveGraphChanges();
    graph.removeNode (freezeCaptureGraphNodeId());
}

} // namespace loom
