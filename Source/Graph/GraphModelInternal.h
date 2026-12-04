#pragma once

// Helpers shared by the GraphModel*.cpp files: port lookup, connection
// validation, channel ranges, tunnel links and the Tarjan SCC finder.
// Private to GraphModel. Nothing outside Source/Graph/GraphModel*.cpp
// should include this.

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

    // Shared by connect() and restoreEdge() so the two can't drift apart.
    // Returns an empty string on success, or the reason for rejection.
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

    // A logical port maps onto a contiguous range within the processor's
    // flat channel space, starting after every earlier same-direction audio
    // port's channels — stable because NodeDescriptor::ports is built once,
    // in a fixed order, by ProjectController::buildDescriptor. Returns
    // nullopt for a Midi/Control port: those aren't wired into the audio
    // graph (M3 has no live implementation for those signal kinds).
    //
    // NodeKind::GroupInput/GroupOutput are the one exception to "built
    // once, in a fixed order": ProjectController::addGroupPort/
    // removeGroupPort let the user add and remove their ports in arbitrary
    // order, so a later port's cumulative-sum offset would shift whenever
    // an earlier one is removed — but GraphModel::setNodePorts only
    // unwires edges whose OWN port stopped existing, it never refreshes a
    // still-valid edge's already-live channel numbers. Left as cumulative
    // summation, that mismatch would silently misroute audio on every port
    // after the removed one. Instead these two kinds get a channel slot
    // derived directly from the port's own id — fixed for that port's
    // whole lifetime, independent of the array's current order/length —
    // capped at PassthroughProcessor::maxChannels, which is always
    // allocated regardless (same "wide fixed live bus" trick
    // MixerProcessor uses).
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

        // NodeKind::AudioSwitch: same id-derived-not-position-summed
        // reasoning as GroupInput/GroupOutput above, for a different
        // motivation — this node, like MidiSwitch, carries Rotation/
        // Weights/active/queued state that references a PortId directly
        // and must survive an unrelated input's removal with no remap
        // pass (see AudioSwitchProcessor.h's own class comment and
        // GraphModel::removeAudioSwitchInput, which relies on this
        // returning the SAME channel range for a surviving input's id
        // regardless of what else was just removed — unlike Mixer's own
        // cumulative-position scheme just below, which removeMixerInput's
        // full-renumber dance exists specifically to keep in sync with).
        // Audio Out (the one fixed, non-removable output port) gets its
        // own separate {0, 2} channel-range slot — the OUTPUT bus's own
        // channel space, entirely distinct from the input bus this
        // function otherwise addresses — rather than an id-derived input
        // slot, since it isn't one of the growable inputs at all.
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

        // NodeKind::DrumKit: pad ports come and go in any order (a pad's
        // Output switched to Port and back), the AudioSwitch rule again. The
        // processor's one wide output bus puts the mix on {0, 2} and pad i
        // on {2 + 2i, 2}, whichever pads currently have a port.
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

    // A tunnel's signal kind is its single port's kind.
    inline std::optional<PortKind> tunnelKindOf (const NodeDescriptor& desc)
    {
        if (! nodeKindIsTunnel (desc.kind) || desc.ports.empty())
            return std::nullopt;
        return desc.ports.front().kind;
    }

    // A hypothetical channel for one tunnel, so a cycle check can ask "what
    // if this tunnel were on that channel" without copying every descriptor.
    struct TunnelChannelOverride
    {
        NodeId id = invalidNodeId;
        juce::String channel;
    };

    // Calls fn(inId, outId, kind) for every Tunnel In -> Tunnel Out pair on
    // the same non-empty channel with the same kind. Control pairs are
    // included; callers that only care about real graph connections skip
    // them.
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

    // Tarjan's SCC, run over the current node/edge set plus one hypothetical
    // extra edge (extraFrom -> extraTo) — this is what lets
    // wouldCreateInvalidCycle answer "if this edge were added, what's the
    // strongly-connected component it would end up in" without actually
    // mutating anything. Recursive rather than iterative: Loom's graphs are
    // authored by hand on a canvas, nowhere near deep enough for stack depth
    // to matter, and the recursive form is the textbook one — no reason to
    // trade clarity for headroom nothing here will use.
    //
    // DESIGN NOTE, the graph it walks is the live render order's, not the
    // canvas's. Control edges are left out: they never become a graph
    // connection (ModulationRouter delivers them between passes), so an
    // Envelope Follower modulating the Gain that feeds it is no cycle. And
    // every edge touching a cycle-breaking node (nodeKindBreaksFeedbackCycle)
    // is left out, since its live input and output halves are separate
    // graph nodes. Every component of size > 1 is then an illegal cycle.
    // The older rule, "a component holding a FeedbackDelay is legal", let a
    // second loop that bypasses the FeedbackDelay into the live graph (A ->
    // B -> FD -> A, then B -> A), and counting Control edges rejected the
    // follower's audio cable, on connect and again on every project load.
    //
    // DESIGN NOTE, which edges a breaker actually cuts: FeedbackDelay's
    // input (capture) and output (tap) are separate live nodes, so every
    // edge touching it is cut. Resampler is split differently: only Audio
    // In lands on the capture node; Trigger In and Audio Out both live on
    // the playback node. Skipping all its edges let Resampler.Audio Out ->
    // X -> Resampler.Trigger In through as legal, a real live cycle the
    // render plan then broke by silencing one leg. So for a Resampler only
    // edges into Audio In are cut; the node's vertex stands for playback.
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
            adjacency[extraFrom].push_back (extraTo);   // callers pass a non-Control edge no breaker cuts
            runTarjan (nodes);
        }

        // Batch form - no hypothetical extra edge, used to validate the
        // graph exactly as it stands (e.g. after a batch restore has
        // already inserted every edge) rather than "if this one more edge
        // were added" - see GraphModel::rejectIllegalCyclesAfterBatchRestore.
        SccFinder (const std::unordered_map<NodeId, NodeDescriptor>& nodes,
                   const std::unordered_map<EdgeId, Edge>& edges,
                   const TunnelChannelOverride& tunnelOverride = {})
        {
            buildAdjacency (nodes, edges, tunnelOverride);
            runTarjan (nodes);
        }

        // The set of nodes in the same strongly-connected component as `id`
        // — size 1 (just itself) if `id` isn't part of any real cycle.
        [[nodiscard]] const std::vector<NodeId>& sccContaining (NodeId id) const
        {
            static const std::vector<NodeId> empty;
            const auto it = sccIndexForNode.find (id);
            return it != sccIndexForNode.end() ? sccs[it->second] : empty;
        }

        // Every strongly-connected component found, including trivial
        // (size 1) ones - used by the batch validator to scan for illegal
        // ones directly rather than querying one node at a time.
        [[nodiscard]] const std::vector<std::vector<NodeId>>& allComponents() const { return sccs; }

    private:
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
                adjacency[id];

            for (const auto& [id, edge] : edges)
            {
                if (edgeCutByCycleBreaker (nodes, edge.fromNode, edge.toNode, edge.toPort))
                    continue;

                const auto from = nodes.find (edge.fromNode);
                const auto* outPort = from != nodes.end() ? findPort (from->second, edge.fromPort, PortDirection::Out)
                                                          : nullptr;
                if (outPort != nullptr && outPort->kind == PortKind::Control)
                    continue;

                adjacency[edge.fromNode].push_back (edge.toNode);
            }

            // An Audio/MIDI tunnel is a real hidden graph connection In ->
            // Out (GraphModel::syncTunnelLinks), so it counts exactly like a
            // cable. A Control tunnel never reaches the graph's render order.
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
