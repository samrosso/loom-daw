#pragma once

// Private helpers for the GraphModel*.cpp files only.

#include "GraphModel.h"
#include "Render/LoomProcessorGraph.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/PassthroughProcessor.h"

#include <algorithm>
#include <optional>

namespace loom::graphmodel_detail
{
    inline const PortDescriptor* findPort (const NodeDescriptor& node, PortId portId, PortDirection direction)
    {
        for (const auto& p : node.ports)
            if (p.id == portId && p.direction == direction)
                return &p;

        return nullptr;
    }

    // Shared by connect() and restoreEdge().
    // Returns empty on success, else the reason.
    inline juce::String validateConnection (const NodeDescriptor& fromNode, PortId fromPort,
                                     const NodeDescriptor& toNode, PortId toPort)
    {
        const auto* outPort = findPort (fromNode, fromPort, PortDirection::Out);
        if (outPort == nullptr)
            return "source port " + juce::String (fromPort) + " not found (or not an output)";

        const auto* inPort = findPort (toNode, toPort, PortDirection::In);
        if (inPort == nullptr)
            return "destination port " + juce::String (toPort) + " not found (or not an input)";

        if (! portKindsCompatible (outPort->kind, inPort->kind))
            return "incompatible port kinds";

        return {};
    }

    struct AudioChannelRange { int offset = 0; int count = 0; };

    // Contiguous channel range, in port-array order.
    // nullopt for Midi/Control ports.
    //
    // GroupInput/GroupOutput ports are removed in any order.
    // setNodePorts never refreshes live channel numbers.
    // So their slots derive from port id instead.
    // Capped at PassthroughProcessor::maxChannels, always allocated.
    inline std::optional<AudioChannelRange> audioChannelRangeForPort (const NodeDescriptor& node, PortId portId,
                                                                PortDirection direction)
    {
        if (node.kind == NodeKind::GroupInput || node.kind == NodeKind::GroupOutput)
        {
            for (const auto& p : node.ports)
            {
                if (p.id != portId || p.direction != direction)
                    continue;

                if (p.kind != PortKind::Audio)
                    return std::nullopt;

                const int slot = static_cast<int> (portId) - 1;
                const int offset = slot * 2;
                if (slot < 0 || offset + 2 > PassthroughProcessor::maxChannels)
                    return std::nullopt;

                return AudioChannelRange { offset, 2 };
            }

            return std::nullopt;
        }

        // AudioSwitch: id-derived too, since state references PortIds.
        // removeAudioSwitchInput relies on stable ranges.
        // Audio Out takes output bus slot {0, 2}.
        if (node.kind == NodeKind::AudioSwitch)
        {
            for (const auto& p : node.ports)
            {
                if (p.id != portId || p.direction != direction || p.kind != PortKind::Audio)
                    continue;

                if (direction == PortDirection::Out)
                    return AudioChannelRange { 0, 2 };

                const int slot = static_cast<int> (portId) - 1;
                if (slot < 0 || slot >= AudioSwitchProcessor::maxInputs)
                    return std::nullopt;

                return AudioChannelRange { slot * 2, 2 };
            }

            return std::nullopt;
        }

        // DrumKit pad ports come in any order.
        // Mix on {0, 2}, pad i on {2 + 2i, 2}.
        if (node.kind == NodeKind::DrumKit)
        {
            for (const auto& p : node.ports)
            {
                if (p.id != portId || p.direction != direction || p.kind != PortKind::Audio
                    || direction != PortDirection::Out)
                    continue;

                if (portId == DrumKitProcessor::audioOutPortId)
                    return AudioChannelRange { 0, 2 };

                const int pad = static_cast<int> (portId) - static_cast<int> (DrumKitProcessor::padPortBase);
                if (pad < 0 || pad >= DrumKitProcessor::numPads)
                    return std::nullopt;

                return AudioChannelRange { 2 + 2 * pad, 2 };
            }

            return std::nullopt;
        }

        int offset = 0;

        for (const auto& p : node.ports)
        {
            if (p.kind != PortKind::Audio || p.direction != direction)
                continue;

            if (p.id == portId)
                return AudioChannelRange { offset, p.channels };

            offset += p.channels;
        }

        return std::nullopt;
    }

    // A tunnel's kind is its port's kind.
    inline std::optional<PortKind> tunnelKindOf (const NodeDescriptor& desc)
    {
        if (! nodeKindIsTunnel (desc.kind) || desc.ports.empty())
            return std::nullopt;
        return desc.ports.front().kind;
    }

    // Hypothetical channel for what-if cycle checks.
    struct TunnelChannelOverride
    {
        NodeId id = invalidNodeId;
        juce::String channel;
    };

    // Calls fn for each same-channel, same-kind tunnel pair.
    // Control pairs included.
    template <typename Fn>
    void forEachTunnelLink (const std::unordered_map<NodeId, NodeDescriptor>& nodes, Fn&& fn,
                            const TunnelChannelOverride& override = {})
    {
        struct Member { NodeId id; juce::String channel; PortKind kind; };
        std::vector<Member> ins, outs;

        for (const auto& [id, desc] : nodes)
        {
            const auto kind = tunnelKindOf (desc);
            if (! kind.has_value())
                continue;

            const auto& channel = id == override.id ? override.channel : desc.tunnelChannel;
            if (channel.isEmpty())
                continue;

            (desc.kind == NodeKind::TunnelIn ? ins : outs).push_back ({ id, channel, *kind });
        }

        for (const auto& in : ins)
            for (const auto& out : outs)
                if (in.channel == out.channel && in.kind == out.kind)
                    fn (in.id, out.id, in.kind);
    }

    // Tarjan's SCC over edges plus one hypothetical edge.
    //
    // DESIGN NOTE: walks the live render order, not canvas.
    // Control edges are skipped: never graph connections.
    // Breaker edges are skipped, so components >1 are illegal.
    // "Component holds FeedbackDelay" let bypass loops through.
    //
    // DESIGN NOTE: Resampler cuts only edges into Audio In.
    // Trigger In and Out share its playback node.
    // Cutting all let a real Trigger loop through.
    inline bool edgeCutByCycleBreaker (const std::unordered_map<NodeId, NodeDescriptor>& nodes,
                                       NodeId fromNode, NodeId toNode, PortId toPort)
    {
        const auto breaker = [&nodes] (NodeId id) -> const NodeDescriptor*
        {
            const auto it = nodes.find (id);
            return it != nodes.end() && nodeKindBreaksFeedbackCycle (it->second.kind) ? &it->second : nullptr;
        };

        if (const auto* from = breaker (fromNode); from != nullptr && from->kind != NodeKind::Resampler)
            return true;

        if (const auto* to = breaker (toNode); to != nullptr)
        {
            if (to->kind != NodeKind::Resampler)
                return true;

            const auto* port = findPort (*to, toPort, PortDirection::In);
            return port == nullptr || port->kind == PortKind::Audio;
        }

        return false;
    }

    class SccFinder
    {
    public:
        SccFinder (const std::unordered_map<NodeId, NodeDescriptor>& nodes,
                   const std::unordered_map<EdgeId, Edge>& edges,
                   NodeId extraFrom, NodeId extraTo)
        {
            buildAdjacency (nodes, edges);
            extraToVertex = vertexFor (extraTo, PortDirection::In);
            // Callers pass uncut non-Control edges.
            adjacency[vertexFor (extraFrom, PortDirection::Out)].push_back (extraToVertex);
            runTarjan (nodes);
        }

        // Batch form, no hypothetical edge.
        // See rejectIllegalCyclesAfterBatchRestore.
        SccFinder (const std::unordered_map<NodeId, NodeDescriptor>& nodes,
                   const std::unordered_map<EdgeId, Edge>& edges,
                   const TunnelChannelOverride& tunnelOverride = {})
        {
            buildAdjacency (nodes, edges, tunnelOverride);
            runTarjan (nodes);
        }

        // `id`'s component; size 1 if not cyclic.
        [[nodiscard]] const std::vector<NodeId>& sccContaining (NodeId id) const
        {
            static const std::vector<NodeId> empty;
            const auto it = sccIndexForNode.find (id);
            return it != sccIndexForNode.end() ? sccs[it->second] : empty;
        }

        // All components, trivial ones included.
        [[nodiscard]] const std::vector<std::vector<NodeId>>& allComponents() const { return sccs; }

        // True if the hypothetical edge closes a loop.
        [[nodiscard]] bool extraEdgeInCycle() const { return sccContaining (extraToVertex).size() > 1; }

        // DESIGN NOTE: a Group endpoint stands for its I/O child.
        // That child is the live node, so inner paths count.
        // Tunnels can cross the boundary; a Group vertex hid them.
        [[nodiscard]] NodeId vertexFor (NodeId id, PortDirection direction) const
        {
            const auto it = groupIo.find (id);
            if (it == groupIo.end())
                return id;
            const auto child = direction == PortDirection::In ? it->second.first : it->second.second;
            return child != invalidNodeId ? child : id;
        }

    private:
        std::unordered_map<NodeId, std::pair<NodeId, NodeId>> groupIo;
        NodeId extraToVertex = invalidNodeId;
        std::unordered_map<NodeId, std::vector<NodeId>> adjacency;
        std::unordered_map<NodeId, int> indices, lowlink;
        std::unordered_map<NodeId, bool> onStack;
        std::vector<NodeId> stack;
        int nextIndex = 0;
        std::vector<std::vector<NodeId>> sccs;
        std::unordered_map<NodeId, size_t> sccIndexForNode;

        void buildAdjacency (const std::unordered_map<NodeId, NodeDescriptor>& nodes,
                             const std::unordered_map<EdgeId, Edge>& edges,
                             const TunnelChannelOverride& tunnelOverride = {})
        {
            for (const auto& [id, desc] : nodes)
            {
                adjacency[id];

                if (desc.parentGroupId == invalidNodeId)
                    continue;
                if (desc.kind == NodeKind::GroupInput)
                    groupIo.try_emplace (desc.parentGroupId, invalidNodeId, invalidNodeId).first->second.first = id;
                else if (desc.kind == NodeKind::GroupOutput)
                    groupIo.try_emplace (desc.parentGroupId, invalidNodeId, invalidNodeId).first->second.second = id;
            }

            for (const auto& [id, edge] : edges)
            {
                if (edgeCutByCycleBreaker (nodes, edge.fromNode, edge.toNode, edge.toPort))
                    continue;

                const auto from = nodes.find (edge.fromNode);
                const auto* outPort = from != nodes.end() ? findPort (from->second, edge.fromPort, PortDirection::Out)
                                                          : nullptr;
                if (outPort != nullptr && outPort->kind == PortKind::Control)
                    continue;

                adjacency[vertexFor (edge.fromNode, PortDirection::Out)]
                    .push_back (vertexFor (edge.toNode, PortDirection::In));
            }

            // Audio/MIDI tunnels are real connections; count them.
            forEachTunnelLink (nodes, [this] (NodeId inId, NodeId outId, PortKind kind)
            {
                if (kind != PortKind::Control)
                    adjacency[inId].push_back (outId);
            }, tunnelOverride);
        }

        void runTarjan (const std::unordered_map<NodeId, NodeDescriptor>& nodes)
        {
            for (const auto& [id, desc] : nodes)
                if (indices.find (id) == indices.end())
                    strongConnect (id);
        }

        void strongConnect (NodeId v)
        {
            indices[v] = nextIndex;
            lowlink[v] = nextIndex;
            ++nextIndex;
            stack.push_back (v);
            onStack[v] = true;

            for (const NodeId w : adjacency[v])
            {
                if (indices.find (w) == indices.end())
                {
                    strongConnect (w);
                    lowlink[v] = std::min (lowlink[v], lowlink[w]);
                }
                else if (onStack[w])
                {
                    lowlink[v] = std::min (lowlink[v], indices[w]);
                }
            }

            if (lowlink[v] == indices[v])
            {
                std::vector<NodeId> component;
                NodeId w;

                do
                {
                    w = stack.back();
                    stack.pop_back();
                    onStack[w] = false;
                    component.push_back (w);
                    sccIndexForNode[w] = sccs.size();
                } while (w != v);

                sccs.push_back (std::move (component));
            }
        }
    };
} // namespace loom::graphmodel_detail
