#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"

#include "../Nodes/LevelTapProcessor.h"
#include "../Nodes/MidiReleaseProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/DrumSynthLayout.h"
#include "../Nodes/MathProcessor.h"
#include "../Nodes/MidiSplitterProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"
#include "../Nodes/PassthroughProcessor.h"

#include <algorithm>
#include <array>
#include <unordered_set>

namespace loom
{

using namespace graphmodel_detail;

GraphModel::GraphModel()
    : graphOwner (std::make_unique<LoomProcessorGraph>()),
      graph (*graphOwner)
{
    // Makes every live node's getPlayHead() resolve to `transport`.
    graph.setPlayHead (&transport);
    graph.getRenderer().setFamilyFunction (&GraphModel::familyOfGraphUid);

    // Output's channel count comes from this graph's count.
    // It defaults to 0 until a device opens.
    // The default Mixer is wired before that happens.
    // addConnection then fails silently: metered but inaudible.
    // 0 in / 2 out matches tests and SettingsBridge's fallback.
    // LoomAudioEngine later overwrites these with device values.
    graph.setPlayConfigDetails (0, 2, 44100.0, 512);
}

GraphModel::~GraphModel() = default;

GraphModel::LiveGraphBatch::LiveGraphBatch (LoomProcessorGraph& g) noexcept : graph (g) { graph.getRenderer().beginBatch(); }
GraphModel::LiveGraphBatch::~LiveGraphBatch() { graph.getRenderer().endBatch(); }

int GraphModel::getTotalLatencySamples() const noexcept { return graph.getLatencySamples(); }

juce::AudioProcessorGraph::NodeID GraphModel::toGraphNodeId (NodeId id) noexcept
{
    // NodeIds count from 1, safely within uint32.
    return juce::AudioProcessorGraph::NodeID { static_cast<uint32_t> (id) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toFeedbackDelayCaptureGraphNodeId (NodeId id) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x80000000u | static_cast<uint32_t> (id) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toResamplerPlaybackGraphNodeId (NodeId id) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x08000000u | static_cast<uint32_t> (id) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toFreezePlayerGraphNodeId (NodeId id) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x04000000u | (static_cast<uint32_t> (id) & 0x03FFFFFFu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::freezeCaptureGraphNodeId() noexcept
{
    // NodeId 0 is never real, so no collision.
    return juce::AudioProcessorGraph::NodeID { 0x04000000u };
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiReleaseGraphNodeId (uint32_t serial) noexcept
{
    // Bit 25 avoids all other id ranges.
    // 24-bit serials wrap long after old ids retire.
    return juce::AudioProcessorGraph::NodeID { 0x02000000u | (serial & 0x00FFFFFFu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toEdgeTapGraphNodeId (EdgeId id) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x40000000u | static_cast<uint32_t> (id) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiSwitchInputGraphNodeId (NodeId id, PortId inputPortId) noexcept
{
    // Bit 29: low 4 bits port, 25 bits node id.
    // Fits MidiSwitchProcessor::maxInputs and any realistic NodeId.
    return juce::AudioProcessorGraph::NodeID { 0x20000000u
                                               | ((static_cast<uint32_t> (id) & 0x1FFFFFFu) << 4)
                                               | (static_cast<uint32_t> (inputPortId) & 0xFu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toScaleFitSideInputGraphNodeId (NodeId id, PortId inputPortId) noexcept
{
    // Shares MidiSwitch packing. One NodeId, one kind: no collision.
    return toMidiSwitchInputGraphNodeId (id, inputPortId);
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiSplitterOutputGraphNodeId (NodeId id, PortId outputPortId) noexcept
{
    // MidiSwitch packing, see toScaleFitSideInputGraphNodeId.
    return toMidiSwitchInputGraphNodeId (id, outputPortId);
}

juce::AudioProcessorGraph::NodeID GraphModel::toButtonMacroButtonGraphNodeId (NodeId id, uint32_t buttonId) noexcept
{
    // Bit 28: low 5 bits button id, 23 node id.
    // 4 bits would wrap button 16 back to 0.
    return juce::AudioProcessorGraph::NodeID { 0x10000000u
                                               | ((static_cast<uint32_t> (id) & 0x7FFFFFu) << 5)
                                               | (buttonId & 0x1Fu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toGroupMidiPortGraphNodeId (NodeId id, PortId portId) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x30000000u
                                               | ((static_cast<uint32_t> (id) & 0xFFFFFu) << 8)
                                               | (static_cast<uint32_t> (portId) & 0xFFu) };
}

bool GraphModel::hasGroupMidiPortNode (const NodeDescriptor& desc, const PortDescriptor& port) noexcept
{
    // Ids past 8 bits collide. They keep the merged pin.
    return (desc.kind == NodeKind::GroupInput || desc.kind == NodeKind::GroupOutput)
           && port.kind == PortKind::Midi && port.id <= 0xFFu;
}

void GraphModel::syncGroupMidiPortNodes (NodeId id, const std::vector<PortDescriptor>& oldPorts)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end()
        || (it->second.kind != NodeKind::GroupInput && it->second.kind != NodeKind::GroupOutput))
        return;

    const auto renderBatch = batchLiveGraphChanges();

    for (const auto& old : oldPorts)
    {
        const auto* kept = findPort (it->second, old.id, old.direction);
        if (kept == nullptr || kept->kind != PortKind::Midi)
            graph.removeNode (toGroupMidiPortGraphNodeId (id, old.id));
    }

    for (const auto& port : it->second.ports)
    {
        const auto hiddenId = toGroupMidiPortGraphNodeId (id, port.id);
        if (! hasGroupMidiPortNode (it->second, port) || graph.getNodeForId (hiddenId) != nullptr)
            continue;

        if (auto node = graph.addNode (std::make_unique<MidiPassthroughProcessor>(), hiddenId))
            if (it->second.isFrozen())
                node->getProcessor()->suspendProcessing (true);
    }
}

std::uint32_t GraphModel::familyOfGraphUid (std::uint32_t uid) noexcept
{
    if ((uid & 0x80000000u) != 0) return uid & 0x7FFFFFFFu;            // FeedbackDelay capture.
    if ((uid & 0xF0000000u) == 0x30000000u) return (uid >> 8) & 0xFFFFFu; // Group I/O MIDI port.
    if ((uid & 0x40000000u) != 0) return 0;                            // edge tap.
    if ((uid & 0x20000000u) != 0) return (uid >> 4) & 0x1FFFFFFu;      // MIDI Clips / ScaleFit / Splitter / Choke port.
    if ((uid & 0x10000000u) != 0) return (uid >> 5) & 0x7FFFFFu;       // ButtonMacro button.
    if ((uid & 0x08000000u) != 0) return uid & 0x07FFFFFFu;            // Resampler playback.
    if ((uid & 0x04000000u) != 0) return uid & 0x03FFFFFFu;            // freeze player, 0 is capture.
    if ((uid & 0x02000000u) != 0) return 0;                            // MIDI release.
    return uid;
}

void GraphModel::refreshSubBlockFamilies()
{
    auto families = routeSubBlockNodes;    for (const auto& [id, desc] : descriptors)
        if (desc.kind == NodeKind::FeedbackDelay)
            families.insert (toGraphNodeId (id).uid);
    graph.getRenderer().setSubBlockFamilies (std::move (families));
}

NodeId GraphModel::addNode (NodeDescriptor descriptor)
{
    const NodeId id = descriptor.id;
    if (descriptor.kind == NodeKind::PluginInstance && descriptor.audioThreadOnly)
        graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, true);
    addLiveNode (descriptor);
    const bool isTunnel = nodeKindIsTunnel (descriptor.kind);
    const auto replaced = descriptors.find (id);
    const bool touchesFeedbackDelay = descriptor.kind == NodeKind::FeedbackDelay
                                      || (replaced != descriptors.end() && replaced->second.kind == NodeKind::FeedbackDelay);
    auto replacedPorts = replaced != descriptors.end() ? replaced->second.ports : std::vector<PortDescriptor> {};
    descriptors[id] = std::move (descriptor);
    syncGroupMidiPortNodes (id, replacedPorts);
    applyFrozenSuspension (id);

    if (touchesFeedbackDelay)
        refreshMaxPassLength();

    if (isTunnel)
    {
        syncTunnelLinks();
        republishModulationRoutes();
    }

    return id;
}

NodeId GraphModel::addPluginNode (NodeDescriptor descriptor, std::unique_ptr<juce::AudioPluginInstance> instance)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.
    const NodeId id = descriptor.id;
    graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, descriptor.audioThreadOnly);
    descriptors[id] = std::move (descriptor);

    if (instance != nullptr)
    {
        graph.addNode (std::move (instance), toGraphNodeId (id));

        // Re-attaches edges already recorded against this id.
        // Load and undo restore edges before the plugin exists.
        // Their wireLiveConnection no-oped, so retry now.
        // Safe: addConnection ignores existing connections.
        for (const auto& [edgeId, edge] : edges)
            if (edge.fromNode == id || edge.toNode == id)
                wireLiveConnection (edge);

        applyFrozenSuspension (id);
        republishModulationRoutes();   // routes bind to the processor.
    }

    return id;
}

void GraphModel::replaceLiveProcessor (NodeId id, std::unique_ptr<juce::AudioPluginInstance> instance)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.
    if (descriptors.find (id) == descriptors.end())
        return;

    // The old instance can never send its Note Offs.
    // Release each receiver now.
    for (const auto& [edgeId, edge] : edges)
        if (edge.fromNode == id && edge.toNode != id)
            releaseMidiEdgeReceiver (edge);

    // removeNode() drops live connections; they're re-wired below.
    graph.removeNode (toGraphNodeId (id));

    if (instance != nullptr)
    {
        graph.addNode (std::move (instance), toGraphNodeId (id));

        for (const auto& [edgeId, edge] : edges)
            if (edge.fromNode == id || edge.toNode == id)
                wireLiveConnection (edge);

        // Fresh instances run; frozen members must stay suspended.
        applyFrozenSuspension (id);
    }

    republishModulationRoutes();   // old routes hold the old processor.
}

void GraphModel::removeNode (NodeId id)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.

    // Fed nodes may lose their key input cable.
    // These edges bypass unwireLiveConnection below.
    std::vector<NodeId> fedNodes;

    for (auto it = edges.begin(); it != edges.end();)
    {
        if (it->second.fromNode == id || it->second.toNode == id)
        {
            if (it->second.toNode != id)
            {
                fedNodes.push_back (it->second.toNode);

                // Release what this source held in the receiver.
                releaseMidiEdgeReceiver (it->second);
            }

            // Edge taps are separate graph nodes keyed by EdgeId.
            // Without this they leak, silently live.
            graph.removeNode (toEdgeTapGraphNodeId (it->second.id));
            edgeTaps.erase (it->second.id);
            it = edges.erase (it);
        }
        else
        {
            ++it;
        }
    }

    for (const auto fed : fedNodes)
        refreshKeyInputWired (fed);

    const auto* desc = getNodeDescriptor (id);
    if (desc != nullptr && desc->kind == NodeKind::FeedbackDelay)
        graph.removeNode (toFeedbackDelayCaptureGraphNodeId (id));

    // Resampler's hidden playback node needs its own removal.
    if (desc != nullptr && desc->kind == NodeKind::Resampler)
        graph.removeNode (toResamplerPlaybackGraphNodeId (id));

    // MidiSwitch's hidden input nodes would otherwise leak.
    if (desc != nullptr && desc->kind == NodeKind::MidiSwitch)
        for (const auto& port : desc->ports)
            if (port.kind == PortKind::Midi && port.direction == PortDirection::In)
                graph.removeNode (toMidiSwitchInputGraphNodeId (id, port.id));

    // ScaleFit's hidden Key/Chord nodes, same leak.
    if (desc != nullptr && (desc->kind == NodeKind::ScaleFit || desc->kind == NodeKind::Chord))
        for (const auto& port : desc->ports)
            if (port.direction == PortDirection::In && ScaleFitProcessor::sideInputForPort (port.id) >= 0)
                graph.removeNode (toScaleFitSideInputGraphNodeId (id, port.id));

    // Drum Synth's hidden Choke In node, same leak.
    if (desc != nullptr && desc->kind == NodeKind::DrumSynth)
        graph.removeNode (toScaleFitSideInputGraphNodeId (id, drumsynth::chokeInPortId));

    // MIDI Splitter's hidden output nodes, same leak.
    if (desc != nullptr && desc->kind == NodeKind::MidiSplitter)
        for (const auto& port : desc->ports)
            if (MidiSplitterProcessor::isOutputPort (port))
                graph.removeNode (toMidiSplitterOutputGraphNodeId (id, port.id));

    // ButtonMacro has only per-button live nodes.
    // They would leak without this loop.
    if (desc != nullptr && desc->kind == NodeKind::ButtonMacro)
        for (const auto& button : desc->buttonMacroButtons)
            graph.removeNode (toButtonMacroButtonGraphNodeId (id, button.id));

    if (desc != nullptr)
        for (const auto& port : desc->ports)
            if (hasGroupMidiPortNode (*desc, port))
                graph.removeNode (toGroupMidiPortGraphNodeId (id, port.id));

    const bool wasTunnel = desc != nullptr && nodeKindIsTunnel (desc->kind);
    const bool wasFeedbackDelay = desc != nullptr && desc->kind == NodeKind::FeedbackDelay;

    // A frozen target's hidden player, same leak.
    dropFreezePlayer (id);

    graph.removeNode (toGraphNodeId (id));
    graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, false);

    descriptors.erase (id);

    if (wasFeedbackDelay)
        refreshMaxPassLength();

    // removeNode dropped the hidden links; forget them here.
    if (wasTunnel)
        syncTunnelLinks();

    republishModulationRoutes();
}

bool GraphModel::wouldCreateInvalidCycle (NodeId from, NodeId to, PortId toPort) const
{
    // Tarjan ignores size-1 components, so check self-loops directly.
    if (from == to)
    {
        const auto it = descriptors.find (from);
        return it == descriptors.end() || ! nodeKindBreaksFeedbackCycle (it->second.kind);
    }

    // Cycles through a cut edge pass the breaker.
    // See edgeCutByCycleBreaker for Resampler's Audio In case.
    if (edgeCutByCycleBreaker (descriptors, from, to, toPort))
        return false;

    // The finder omits breakers, so any new component is illegal.
    const SccFinder finder (descriptors, edges, from, to);
    return finder.extraEdgeInCycle();
}

EdgeId GraphModel::connect (NodeId from, PortId fromPort, NodeId to, PortId toPort)
{
    const auto fromIt = descriptors.find (from);
    const auto toIt = descriptors.find (to);

    if (fromIt == descriptors.end() || toIt == descriptors.end())
    {
        juce::Logger::writeToLog ("GraphModel::connect: unknown node (from=" + juce::String (from)
                                  + ", to=" + juce::String (to) + ")");
        return invalidEdgeId;
    }

    if (const auto error = validateConnection (fromIt->second, fromPort, toIt->second, toPort);
        error.isNotEmpty())
    {
        juce::Logger::writeToLog ("GraphModel::connect: rejected - " + error);
        return invalidEdgeId;
    }

    // Refuse exact duplicate wires: they only double signal.
    // Splicing could otherwise stack copies.
    for (const auto& [existingId, existing] : edges)
    {
        if (existing.fromNode == from && existing.fromPort == fromPort
            && existing.toNode == to && existing.toPort == toPort)
        {
            juce::Logger::writeToLog ("GraphModel::connect: rejected - edge " + juce::String (existingId)
                                      + " already wires these two ports");
            return invalidEdgeId;
        }
    }

    // DESIGN NOTE: Control edges skip the cycle check.
    // They never reach the audio render order.
    // A loop is just one-block-delayed feedback.
    const auto* outPortForKind = findPort (fromIt->second, fromPort, PortDirection::Out);
    const bool isControlEdge = outPortForKind != nullptr && outPortForKind->kind == PortKind::Control;

    if (! isControlEdge && wouldCreateInvalidCycle (from, to, toPort))
    {
        juce::Logger::writeToLog ("GraphModel::connect: rejected - would create a cycle "
                                  "without a FeedbackDelay node (§4.2)");
        return invalidEdgeId;
    }

    const EdgeId id = nextEdgeId++;
    Edge edge { id, from, fromPort, to, toPort };

    // Math input cables start at full depth.
    // Inert-at-0 would look broken. See MathProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::Math && MathProcessor::isInputParamId (toPort))
        edge.amount = 1.0f;

    // Same for Mod Clips inputs, see AudioSwitchProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::ModSwitch)
        if (const auto* inPort = findPort (toIt->second, toPort, PortDirection::In);
            inPort != nullptr && isSwitchableAudioSwitchInputPort (*inPort))
            edge.amount = 1.0f;

    // Same for Noise Sample In, see NoiseModulatorProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::NoiseModulator
        && toPort == NoiseModulatorProcessor::sampleInPortId)
        edge.amount = 1.0f;

    // Tunnel In legs pass through; depth sits after Tunnel Out.
    // republishModulationRoutes never reads this value.
    if (isControlEdge && toIt->second.kind == NodeKind::TunnelIn)
        edge.amount = 1.0f;

    edges[id] = edge;
    wireLiveConnection (edge);

    if (isControlEdge)
        republishModulationRoutes();

    return id;
}

bool GraphModel::restoreEdge (EdgeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount,
                               bool unipolar, bool skipCycleCheck)
{
    const auto fromIt = descriptors.find (from);
    const auto toIt = descriptors.find (to);

    if (fromIt == descriptors.end() || toIt == descriptors.end())
    {
        juce::Logger::writeToLog ("GraphModel::restoreEdge: unknown node for edge " + juce::String (id));
        return false;
    }

    if (const auto error = validateConnection (fromIt->second, fromPort, toIt->second, toPort);
        error.isNotEmpty())
    {
        juce::Logger::writeToLog ("GraphModel::restoreEdge: rejected edge " + juce::String (id)
                                  + " - " + error);
        return false;
    }

    // Control edges skip cycle checks, see connect().
    const auto* outPortForKind = findPort (fromIt->second, fromPort, PortDirection::Out);
    const bool isControlEdge = outPortForKind != nullptr && outPortForKind->kind == PortKind::Control;

    // Batch restore defers the cycle check to one pass.
    // See rejectIllegalCyclesAfterBatchRestore().
    if (! skipCycleCheck && ! isControlEdge && wouldCreateInvalidCycle (from, to, toPort))
    {
        juce::Logger::writeToLog ("GraphModel::restoreEdge: rejected edge " + juce::String (id)
                                  + " - would create a cycle without a FeedbackDelay node (§4.2)");
        return false;
    }

    const Edge edge { id, from, fromPort, to, toPort, amount, unipolar };
    edges[id] = edge;
    nextEdgeId = juce::jmax (nextEdgeId, id + 1);
    wireLiveConnection (edge);

    if (isControlEdge)
        republishModulationRoutes();

    return true;
}

void GraphModel::rejectIllegalCyclesAfterBatchRestore()
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.

    const auto isControlEdgeSource = [this] (const Edge& edge)
    {
        const auto* fromDesc = getNodeDescriptor (edge.fromNode);
        const auto* outPort = fromDesc != nullptr ? findPort (*fromDesc, edge.fromPort, PortDirection::Out) : nullptr;
        return outPort != nullptr && outPort->kind == PortKind::Control;
    };

    const auto reject = [this] (EdgeId edgeId)
    {
        juce::Logger::writeToLog ("GraphModel::rejectIllegalCyclesAfterBatchRestore: rejected edge "
                                  + juce::String (edgeId) + " - would create a cycle without a FeedbackDelay node (§4.2)");
        disconnect (edgeId);
    };

    // Tarjan misses self-loops; non-breaker ones are illegal.
    std::vector<EdgeId> selfLoops;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode != edge.toNode || isControlEdgeSource (edge))
            continue;

        const auto it = descriptors.find (edge.fromNode);
        if (it == descriptors.end() || ! nodeKindBreaksFeedbackCycle (it->second.kind))
            selfLoops.push_back (edgeId);
    }
    for (const auto edgeId : selfLoops)
        reject (edgeId);

    // DESIGN NOTE: only each loop's closing edge goes.
    // The highest EdgeId was restored last, closing it.
    // connect() would have refused that one.
    // Repeat until none left. Same file, same losses.
    // Each pass breaks a cycle, so this ends.
    for (;;)
    {
        const SccFinder finder (descriptors, edges);
        std::vector<EdgeId> closing;

        for (const auto& component : finder.allComponents())
        {
            if (component.size() <= 1)
                continue;

            const std::unordered_set<NodeId> members (component.begin(), component.end());
            std::optional<EdgeId> last;

            for (const auto& [edgeId, edge] : edges)
                if (members.count (finder.vertexFor (edge.fromNode, PortDirection::Out)) != 0
                    && members.count (finder.vertexFor (edge.toNode, PortDirection::In)) != 0
                    && ! isControlEdgeSource (edge)
                    && ! edgeCutByCycleBreaker (descriptors, edge.fromNode, edge.toNode, edge.toPort)
                    && (! last.has_value() || edgeId > *last))
                    last = edgeId;

            if (last.has_value())
                closing.push_back (*last);
        }

        if (closing.empty())
            break;

        for (const auto edgeId : closing)
            reject (edgeId);
    }
}

void GraphModel::disconnect (EdgeId id)
{
    const auto it = edges.find (id);
    if (it == edges.end())
        return;

    unwireLiveConnection (it->second);
    edges.erase (it);
    republishModulationRoutes();
}

void GraphModel::setNodePorts (NodeId id, std::vector<PortDescriptor> ports, std::vector<PluginBusDescriptor> buses)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    const auto renderBatch = batchLiveGraphChanges();

    // Unwire edges the new ports orphan, before the swap.
    // Channel ranges come from the old port list.
    auto portExists = [&ports] (PortId portId, PortDirection direction)
    {
        for (const auto& p : ports)
            if (p.id == portId && p.direction == direction)
                return true;
        return false;
    };

    // Audio channel ranges per end; -1 for other kinds.
    const auto channelWiring = [this] (const Edge& edge)
    {
        std::array<int, 4> wiring { -1, -1, -1, -1 };
        const auto from = resolveLiveEndpoint (edge.fromNode, edge.fromPort, PortDirection::Out);
        const auto to = resolveLiveEndpoint (edge.toNode, edge.toPort, PortDirection::In);

        if (from.has_value())
        {
            if (const auto range = audioChannelRangeForPort (*from->descriptor, from->portId, from->direction))
            {
                wiring[0] = range->offset;
                wiring[1] = range->count;
            }
        }

        if (to.has_value())
        {
            if (const auto range = audioChannelRangeForPort (*to->descriptor, to->portId, to->direction))
            {
                wiring[2] = range->offset;
                wiring[3] = range->count;
            }
        }

        return wiring;
    };

    std::vector<EdgeId> orphaned;
    std::vector<std::pair<EdgeId, std::array<int, 4>>> survivors;
    std::vector<NodeId> fedNodes;
    bool orphanedControlEdge = false;

    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode != id && edge.toNode != id)
            continue;

        const bool stillValid =
            (edge.fromNode != id || portExists (edge.fromPort, PortDirection::Out))
            && (edge.toNode != id || portExists (edge.toPort, PortDirection::In));

        if (stillValid)
        {
            survivors.emplace_back (edgeId, channelWiring (edge));
            continue;
        }

        const auto* fromDesc = getNodeDescriptor (edge.fromNode);
        const auto* outPort = fromDesc != nullptr ? findPort (*fromDesc, edge.fromPort, PortDirection::Out) : nullptr;
        orphanedControlEdge = orphanedControlEdge || (outPort != nullptr && outPort->kind == PortKind::Control);

        unwireLiveConnection (edge);
        orphaned.push_back (edgeId);
        fedNodes.push_back (edge.toNode);
    }

    auto oldPorts = std::move (it->second.ports);
    it->second.ports = std::move (ports);
    it->second.pluginInputBuses = std::move (buses);
    syncGroupMidiPortNodes (id, oldPorts);

    // Don't leave dangling metadata, as removeNode() does.
    for (const auto edgeId : orphaned)
        edges.erase (edgeId);

    // Bus changes shift channel offsets of surviving ports.
    for (const auto& [edgeId, oldWiring] : survivors)
    {
        const auto& edge = edges.at (edgeId);
        if (channelWiring (edge) == oldWiring)
            continue;

        unwireLiveConnection (edge);
        wireLiveConnection (edge);
    }

    // unwire ignored one edge each; siblings may also be gone.
    for (const auto fed : fedNodes)
        refreshKeyInputWired (fed);

    if (orphanedControlEdge)
        republishModulationRoutes();
}

void GraphModel::setNodePosition (NodeId id, juce::Point<float> position)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.canvasPosition = position;
}

void GraphModel::setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::PluginInstance)
        return;

    it->second.audioThreadOnly = audioThreadOnly;
    graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, audioThreadOnly);
}

//==============================================================================
// Subgraph freeze

bool GraphModel::containsNode (NodeId id) const { return descriptors.find (id) != descriptors.end(); }
bool GraphModel::containsEdge (EdgeId id) const { return edges.find (id) != edges.end(); }

const NodeDescriptor* GraphModel::getNodeDescriptor (NodeId id) const
{
    const auto it = descriptors.find (id);
    return it != descriptors.end() ? &it->second : nullptr;
}

const Edge* GraphModel::getEdge (EdgeId id) const
{
    const auto it = edges.find (id);
    return it != edges.end() ? &it->second : nullptr;
}

juce::AudioProcessor* GraphModel::getLiveProcessor (NodeId id) const noexcept
{
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        return node->getProcessor();

    return nullptr;
}

juce::AudioProcessor* GraphModel::getResamplerPlaybackProcessor (NodeId id) const noexcept
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Resampler)
        return nullptr;

    if (auto* node = graph.getNodeForId (toResamplerPlaybackGraphNodeId (id)))
        return node->getProcessor();

    return nullptr;
}

float GraphModel::getEdgeLevel (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getLevel() : 0.0f;
}

float GraphModel::getEdgeRmsLevel (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getRmsLevel() : 0.0f;
}

float GraphModel::getEdgeRmsLeft (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getRmsLeft() : 0.0f;
}

float GraphModel::getEdgeRmsRight (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getRmsRight() : 0.0f;
}

float GraphModel::getEdgePeakLeft (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getPeakLeft() : 0.0f;
}

float GraphModel::getEdgePeakRight (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getPeakRight() : 0.0f;
}

float GraphModel::getEdgeTruePeakLeft (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getTruePeakLeft() : 0.0f;
}

float GraphModel::getEdgeTruePeakRight (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getTruePeakRight() : 0.0f;
}

uint32_t GraphModel::getEdgeClipCount (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getClipCount() : 0u;
}

float GraphModel::getEdgeDominantTone (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getDominantTone() : 0.0f;
}

int GraphModel::getEdgeMidiNote (EdgeId id) const noexcept
{
    const auto it = edgeTaps.find (id);
    return it != edgeTaps.end() ? it->second->getLastNoteNumber() : -1;
}

float GraphModel::getEdgeControlValue (EdgeId id) const noexcept
{
    return router.tryGetEdgeContribution (id).value_or (0.0f);
}

void GraphModel::clear (const std::unordered_set<NodeId>& keepLiveNodeIds)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.

    // Only live plugins are kept. Others rebuild cheaply
    // and may own hidden helper nodes.
    std::vector<juce::AudioProcessorGraph::NodeID> keptGraphIds;
    for (const auto id : keepLiveNodeIds)
    {
        const auto it = descriptors.find (id);
        if (it != descriptors.end() && it->second.kind == NodeKind::PluginInstance
            && graph.getNodeForId (toGraphNodeId (id)) != nullptr)
            keptGraphIds.push_back (toGraphNodeId (id));
    }

    // Kept plugins keep playing, so release held MIDI.
    // Else notes hang if the cable isn't restored.
    std::vector<std::pair<std::shared_ptr<const MidiHeldNotes>, juce::AudioProcessorGraph::NodeID>> keptReleases;
    for (const auto& [edgeId, edge] : edges)
    {
        const auto tapIt = edgeTaps.find (edgeId);
        if (tapIt == edgeTaps.end() || ! tapIt->second->isMidi())
            continue;

        if (const auto receiver = liveReceiverOf (edge);
            receiver.has_value() && std::find (keptGraphIds.begin(), keptGraphIds.end(), *receiver) != keptGraphIds.end())
            keptReleases.emplace_back (tapIt->second->getHeldNotes(), *receiver);
    }

    if (keptGraphIds.empty())
    {
        graph.clear();
    }
    else
    {
        std::vector<juce::AudioProcessorGraph::NodeID> toRemove;
        for (const auto* node : graph.getNodes())
            if (std::find (keptGraphIds.begin(), keptGraphIds.end(), node->nodeID) == keptGraphIds.end())
                toRemove.push_back (node->nodeID);

        for (const auto graphId : toRemove)
            graph.removeNode (graphId);

        // Removing taps already disconnected them. Belt and braces.
        for (const auto graphId : keptGraphIds)
            graph.disconnectNode (graphId);
    }

    // Old release nodes went with everything else.
    midiReleases.clear();
    for (const auto& [held, receiver] : keptReleases)
        startMidiRelease (held, receiver);

    graph.getRenderer().clearAudioThreadOnly();
    descriptors.clear();
    edges.clear();
    edgeTaps.clear();
    liveTunnelLinks.clear();   // graph nodes are already gone.
    freezePlayerSources.clear();   // players and captures are gone too.
    nextEdgeId = 1;
    refreshMaxPassLength();

    // Nothing is left, so this publishes an empty table.
    // loadInto() then rebuilds routes incrementally.
    // Router base/source cells are deliberately kept.
    // Reload reuses NodeIds, so those cells still apply.
    republishModulationRoutes();
}

} // namespace loom
