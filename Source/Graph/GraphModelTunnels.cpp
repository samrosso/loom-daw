// Tunnel In/Out nodes: channel assignment, cycle checks and the
// hidden links between paired tunnels.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/ParameterizedNode.h"

#include <algorithm>

namespace loom
{
using namespace graphmodel_detail;


bool GraphModel::tunnelChannelWouldCreateCycle (NodeId id, const juce::String& channel) const
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return false;

    const auto kind = tunnelKindOf (it->second);
    if (! kind.has_value() || *kind == PortKind::Control)
        return false;

    const SccFinder finder (descriptors, edges, TunnelChannelOverride { id, channel.trim() });

    // The finder leaves Control edges and cycle breakers out (see its
    // DESIGN NOTE), so any component of size > 1 is an illegal loop. A loop
    // the move closes runs through this tunnel's own link, so only its
    // component counts, as connect() only asks about the new edge's.
    return finder.sccContaining (id).size() > 1;
}

bool GraphModel::setTunnel (NodeId id, juce::String channel, PortKind kind)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindIsTunnel (it->second.kind))
        return false;

    channel = channel.trim();
    const auto currentKind = tunnelKindOf (it->second);
    const bool kindChanges = ! currentKind.has_value() || *currentKind != kind;

    // A retype drops every cable on this tunnel, so it cannot close a cycle.
    // Moving a still-wired tunnel to another channel can.
    if (! kindChanges && channel != it->second.tunnelChannel && tunnelChannelWouldCreateCycle (id, channel))
    {
        juce::Logger::writeToLog ("GraphModel::setTunnel: rejected - channel \"" + channel
                                  + "\" would create a cycle without a FeedbackDelay node");
        return false;
    }

    const auto renderBatch = batchLiveGraphChanges();

    if (kindChanges)
        setNodePorts (id, { tunnelPortDescriptor (it->second.kind, kind) }, {});

    descriptors[id].tunnelChannel = channel;

    syncTunnelLinks();
    republishModulationRoutes();
    return true;
}

void GraphModel::wireTunnelLink (NodeId inId, NodeId outId, PortKind kind)
{
    const auto from = toGraphNodeId (inId);
    const auto to = toGraphNodeId (outId);

    if (kind == PortKind::Midi)
    {
        graph.addConnection ({ { from, juce::AudioProcessorGraph::midiChannelIndex },
                               { to, juce::AudioProcessorGraph::midiChannelIndex } });
        return;
    }

    // A tunnel's audio port is its node's only one: channels 0 and 1.
    for (int ch = 0; ch < 2; ++ch)
        graph.addConnection ({ { from, ch }, { to, ch } });
}

void GraphModel::unwireTunnelLink (NodeId inId, NodeId outId, PortKind kind)
{
    const auto from = toGraphNodeId (inId);
    const auto to = toGraphNodeId (outId);

    if (kind == PortKind::Midi)
    {
        graph.removeConnection ({ { from, juce::AudioProcessorGraph::midiChannelIndex },
                                  { to, juce::AudioProcessorGraph::midiChannelIndex } });
        return;
    }

    for (int ch = 0; ch < 2; ++ch)
        graph.removeConnection ({ { from, ch }, { to, ch } });
}

void GraphModel::syncTunnelLinks()
{
    const auto renderBatch = batchLiveGraphChanges();

    std::map<std::pair<NodeId, NodeId>, PortKind> wanted;
    forEachTunnelLink (descriptors, [&wanted] (NodeId inId, NodeId outId, PortKind kind)
    {
        if (kind != PortKind::Control)
            wanted[{ inId, outId }] = kind;
    });

    for (auto it = liveTunnelLinks.begin(); it != liveTunnelLinks.end();)
    {
        const auto keep = wanted.find (it->first);
        if (keep != wanted.end() && keep->second == it->second)
        {
            ++it;
            continue;
        }

        unwireTunnelLink (it->first.first, it->first.second, it->second);
        it = liveTunnelLinks.erase (it);
    }

    for (const auto& [link, kind] : wanted)
    {
        if (liveTunnelLinks.count (link) != 0)
            continue;

        wireTunnelLink (link.first, link.second, kind);
        liveTunnelLinks[link] = kind;
    }
}

} // namespace loom
