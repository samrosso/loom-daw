#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"

#include "../Nodes/LevelTapProcessor.h"
#include "../Nodes/MidiReleaseProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/MathProcessor.h"
#include "../Nodes/MidiSplitterProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"

#include <algorithm>
#include <unordered_set>

namespace loom
{

using namespace graphmodel_detail;

GraphModel::GraphModel()
    : graphOwner (std::make_unique<LoomProcessorGraph>()),
      graph (*graphOwner)
{
    // M10: see TransportState's class comment — this is what makes every
    // live node's getPlayHead() (native, plugin, or PianoRollProcessor)
    // resolve to it.
    graph.setPlayHead (&transport);
    graph.getRenderer().setFamilyFunction (&GraphModel::familyOfGraphUid);

    // A NodeKind::Output node's live processor is a real
    // juce::AudioProcessorGraph::AudioGraphIOProcessor(audioOutputNode) —
    // its own reported channel count is derived from THIS graph's own
    // getTotalNumOutputChannels() (see AudioGraphIOProcessor::
    // setParentGraph in the vendored JUCE source), which defaults to 0
    // until something calls setPlayConfigDetails. LoomAudioEngine only does
    // that once a real audio device actually opens
    // (audioDeviceAboutToStart) — but ProjectController's constructor
    // pre-wires a default Mixer straight into Output before that ever
    // happens, so wireLiveConnection's addConnection calls into a
    // 0-channel Output node would silently fail (JUCE's addConnection
    // rejects an out-of-range channel index rather than erroring), leaving
    // the LevelTapProcessor on that edge still receiving (and metering)
    // audio from the Mixer side while never actually reaching the real
    // device output — audible only after the user re-makes the wire by
    // hand once the graph's channel count is finally correct. Matches the
    // "0 in / 2 out" convention every test file that manually calls
    // setPlayConfigDetails on a bare GraphModel already uses, and what
    // SettingsBridge::start's deviceManager.initialiseWithDefaultDevices(0, 2)
    // requests as its guaranteed-to-succeed fallback — see its own
    // comment. LoomAudioEngine's later setPlayConfigDetails call (with the
    // real device's sample rate/block size once one opens) simply
    // overwrites these placeholder values the same way it always could.
    graph.setPlayConfigDetails (0, 2, 44100.0, 512);
}

GraphModel::~GraphModel() = default;

GraphModel::LiveGraphBatch::LiveGraphBatch (LoomProcessorGraph& g) noexcept : graph (g) { graph.getRenderer().beginBatch(); }
GraphModel::LiveGraphBatch::~LiveGraphBatch() { graph.getRenderer().endBatch(); }

int GraphModel::getTotalLatencySamples() const noexcept { return graph.getLatencySamples(); }

juce::AudioProcessorGraph::NodeID GraphModel::toGraphNodeId (NodeId id) noexcept
{
    // NodeId is ProjectController's monotonic counter starting at 1 — safely
    // within uint32_t for any realistic session. AudioProcessorGraph::NodeID
    // itself only ever stores a uint32 regardless.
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
    // NodeId 0 is never a real node, so this can't collide with a player.
    return juce::AudioProcessorGraph::NodeID { 0x04000000u };
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiReleaseGraphNodeId (uint32_t serial) noexcept
{
    // Bit 25: free of the plain NodeId range, the edge taps (bit 30) and the
    // freeze players (bit 26 plus a 26-bit id). The low 24 bits wrap after
    // 16 million releases, each retired within seconds, so ids never meet.
    return juce::AudioProcessorGraph::NodeID { 0x02000000u | (serial & 0x00FFFFFFu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toEdgeTapGraphNodeId (EdgeId id) noexcept
{
    return juce::AudioProcessorGraph::NodeID { 0x40000000u | static_cast<uint32_t> (id) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiSwitchInputGraphNodeId (NodeId id, PortId inputPortId) noexcept
{
    // Third reserved high bit (see this method's own header comment,
    // 0x20000000, bit 29) leaves 29 low bits free - split low 4 bits (16
    // slots, comfortably more than MidiSwitchProcessor::maxInputs == 8) for
    // the input port id, the remaining 25 bits (well over 33 million) for
    // the node id, so (id << 4) | portId can't collide with itself across
    // different nodes either - NodeId is a monotonic counter starting at 1
    // (ProjectController::nextNodeId), nowhere near that range for any
    // realistic session.
    return juce::AudioProcessorGraph::NodeID { 0x20000000u
                                               | ((static_cast<uint32_t> (id) & 0x1FFFFFFu) << 4)
                                               | (static_cast<uint32_t> (inputPortId) & 0xFu) };
}

juce::AudioProcessorGraph::NodeID GraphModel::toScaleFitSideInputGraphNodeId (NodeId id, PortId inputPortId) noexcept
{
    // MidiSwitch's (node id, port id) packing. A NodeId belongs to one node
    // of one kind, so a ScaleFit and a MidiSwitch can never collide here.
    return toMidiSwitchInputGraphNodeId (id, inputPortId);
}

juce::AudioProcessorGraph::NodeID GraphModel::toMidiSplitterOutputGraphNodeId (NodeId id, PortId outputPortId) noexcept
{
    // MidiSwitch's (node id, port id) packing, see toScaleFitSideInputGraphNodeId.
    return toMidiSwitchInputGraphNodeId (id, outputPortId);
}

juce::AudioProcessorGraph::NodeID GraphModel::toButtonMacroButtonGraphNodeId (NodeId id, uint32_t buttonId) noexcept
{
    // Fourth reserved high bit (0x10000000, bit 28) — see this method's own
    // header comment. Low 5 bits (32 slots, comfortably more than
    // ButtonMacroButtonProcessor::maxButtons == 16) hold the button's own
    // 1-based id — 4 bits would only reach 15, wrapping button id 16 back
    // to 0 — the remaining 23 bits (over 8 million) hold the node id, nowhere
    // near a realistic session's NodeId range.
    return juce::AudioProcessorGraph::NodeID { 0x10000000u
                                               | ((static_cast<uint32_t> (id) & 0x7FFFFFu) << 5)
                                               | (buttonId & 0x1Fu) };
}

std::uint32_t GraphModel::familyOfGraphUid (std::uint32_t uid) noexcept
{
    if ((uid & 0x80000000u) != 0) return uid & 0x7FFFFFFFu;            // FeedbackDelay capture
    if ((uid & 0x40000000u) != 0) return 0;                            // edge tap
    if ((uid & 0x20000000u) != 0) return (uid >> 4) & 0x1FFFFFFu;      // MIDI Clips / ScaleFit / Splitter port
    if ((uid & 0x10000000u) != 0) return (uid >> 5) & 0x7FFFFFu;       // ButtonMacro button
    if ((uid & 0x08000000u) != 0) return uid & 0x07FFFFFFu;            // Resampler playback
    if ((uid & 0x04000000u) != 0) return uid & 0x03FFFFFFu;            // freeze player (0: the capture)
    if ((uid & 0x02000000u) != 0) return 0;                            // MIDI release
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
    descriptors[id] = std::move (descriptor);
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
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below
    const NodeId id = descriptor.id;
    graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, descriptor.audioThreadOnly);
    descriptors[id] = std::move (descriptor);

    if (instance != nullptr)
    {
        graph.addNode (std::move (instance), toGraphNodeId (id));

        // M8, §7: re-attaches any edges already recorded against this id.
        // A brand-new plugin load (M5-M7's only caller until now) has none
        // yet, so this is a no-op there. It matters for ProjectController's
        // reload path (project-file load, undo/redo) — ProjectState::
        // loadInto() restores metadata and edges for every node, including
        // plugin nodes, *before* their live processor exists (see
        // GraphModel::NodeKindTraits::createProcessor's PluginInstance gap), so
        // restoreEdge()'s wireLiveConnection() call silently no-ops for any
        // edge touching one. Retrying here, now that the live node exists,
        // is what actually reconnects it. Safe to call unconditionally even
        // when a connection is already live - AudioProcessorGraph::
        // addConnection() is a no-op for a connection that already exists.
        for (const auto& [edgeId, edge] : edges)
            if (edge.fromNode == id || edge.toNode == id)
                wireLiveConnection (edge);

        applyFrozenSuspension (id);
    }

    return id;
}

void GraphModel::replaceLiveProcessor (NodeId id, std::unique_ptr<juce::AudioPluginInstance> instance)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below
    if (descriptors.find (id) == descriptors.end())
        return;

    // The old instance's MIDI output can never send the Note Offs for what
    // it left held downstream (a crash restart, a background reload), and
    // the fresh one never knew about them: release each receiver now.
    for (const auto& [edgeId, edge] : edges)
        if (edge.fromNode == id && edge.toNode != id)
            releaseMidiEdgeReceiver (edge);

    // graph.removeNode() drops the old processor's live connections along
    // with it — re-wired below via the same edges-touching-`id` loop
    // addPluginNode() already uses, so the caller doesn't have to know
    // which edges those were.
    graph.removeNode (toGraphNodeId (id));

    if (instance != nullptr)
    {
        graph.addNode (std::move (instance), toGraphNodeId (id));

        for (const auto& [edgeId, edge] : edges)
            if (edge.fromNode == id || edge.toNode == id)
                wireLiveConnection (edge);

        // A fresh instance (crash restart, background load) starts running;
        // a frozen member must stay suspended.
        applyFrozenSuspension (id);
    }
}

void GraphModel::removeNode (NodeId id)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below

    // Nodes this one fed: their key input may just have lost its cable.
    // These edges bypass unwireLiveConnection below.
    std::vector<NodeId> fedNodes;

    for (auto it = edges.begin(); it != edges.end();)
    {
        if (it->second.fromNode == id || it->second.toNode == id)
        {
            if (it->second.toNode != id)
            {
                fedNodes.push_back (it->second.toNode);

                // The receiver stays: release what this source held there.
                releaseMidiEdgeReceiver (it->second);
            }

            // graph.removeNode(id) below also deletes any live connections
            // touching the node being removed, but each erased edge's own
            // tap node (wireLiveConnection) is a separate graph node keyed
            // by EdgeId, not NodeId — it would otherwise leak as an
            // orphaned, silently-live node with one dangling side.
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

    // Resampler node design: the hidden PLAYBACK half is its own separate
    // graph node (toResamplerPlaybackGraphNodeId), not covered by the
    // plain toGraphNodeId(id) removal below (which only ever tears down
    // the CAPTURE half for this NodeKind) - same "would otherwise leak as
    // an orphaned node" hazard the FeedbackDelay cleanup just above guards
    // against.
    if (desc != nullptr && desc->kind == NodeKind::Resampler)
        graph.removeNode (toResamplerPlaybackGraphNodeId (id));

    // Each MidiSwitch input's hidden MidiSwitchInputProcessor is its own
    // separate graph node (toMidiSwitchInputGraphNodeId), not covered by
    // the plain toGraphNodeId(id) removal below — same "would otherwise
    // leak as an orphaned node" hazard the edge-tap cleanup above already
    // guards against, just for this node's own hidden inputs rather than
    // its edges'.
    if (desc != nullptr && desc->kind == NodeKind::MidiSwitch)
        for (const auto& port : desc->ports)
            if (port.kind == PortKind::Midi && port.direction == PortDirection::In)
                graph.removeNode (toMidiSwitchInputGraphNodeId (id, port.id));

    // ScaleFit's hidden Key/Chord side-input nodes, same leak hazard.
    if (desc != nullptr && desc->kind == NodeKind::ScaleFit)
        for (const auto& port : desc->ports)
            if (port.direction == PortDirection::In && ScaleFitProcessor::sideInputForPort (port.id) >= 0)
                graph.removeNode (toScaleFitSideInputGraphNodeId (id, port.id));

    // A MIDI Splitter's hidden per-output nodes, same leak hazard.
    if (desc != nullptr && desc->kind == NodeKind::MidiSplitter)
        for (const auto& port : desc->ports)
            if (MidiSplitterProcessor::isOutputPort (port))
                graph.removeNode (toMidiSplitterOutputGraphNodeId (id, port.id));

    // Each ButtonMacro button's own hidden ButtonMacroButtonProcessor is its
    // own separate graph node (toButtonMacroButtonGraphNodeId) — there is no
    // live node AT toGraphNodeId(id) for a ButtonMacro node at all (see
    // addLiveButtonMacroNode), so without this loop every button's live
    // node would leak as an orphaned node once the descriptor itself is
    // erased below, the same hazard the MidiSwitch cleanup just above
    // guards against.
    if (desc != nullptr && desc->kind == NodeKind::ButtonMacro)
        for (const auto& button : desc->buttonMacroButtons)
            graph.removeNode (toButtonMacroButtonGraphNodeId (id, button.id));

    const bool wasTunnel = desc != nullptr && nodeKindIsTunnel (desc->kind);
    const bool wasFeedbackDelay = desc != nullptr && desc->kind == NodeKind::FeedbackDelay;

    // A frozen target's hidden player, same leak hazard again.
    dropFreezePlayer (id);

    graph.removeNode (toGraphNodeId (id));
    graph.getRenderer().setAudioThreadOnly (toGraphNodeId (id).uid, false);

    descriptors.erase (id);

    if (wasFeedbackDelay)
        refreshMaxPassLength();

    // graph.removeNode above already dropped this tunnel's hidden links;
    // this forgets them and leaves every other link untouched.
    if (wasTunnel)
        syncTunnelLinks();

    republishModulationRoutes();
}

bool GraphModel::wouldCreateInvalidCycle (NodeId from, NodeId to, PortId toPort) const
{
    // A self-loop is the degenerate one-node cycle and Tarjan's SCC won't
    // flag it as a component of size > 1 (its "cycle-ness" is the self-edge,
    // not extra members) — checked directly instead.
    if (from == to)
    {
        const auto it = descriptors.find (from);
        return it == descriptors.end() || ! nodeKindBreaksFeedbackCycle (it->second.kind);
    }

    // Any cycle through an edge a breaker cuts passes that breaker. See
    // edgeCutByCycleBreaker for why a Resampler cuts only its Audio In.
    if (edgeCutByCycleBreaker (descriptors, from, to, toPort))
        return false;

    // The finder leaves cycle breakers out (see its DESIGN NOTE), so any
    // component the new edge closes is a loop no FeedbackDelay cuts.
    const SccFinder finder (descriptors, edges, from, to);
    return finder.sccContaining (to).size() > 1;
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

    // An exact copy of an existing wire (same output port, same input port)
    // is refused: it would only double the signal. Dropping a node onto a
    // cable could otherwise stack several copies of the same wire, since
    // the splice reconnects ports that may already be wired.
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

    // DESIGN NOTE: a Control edge is exempt from the cycle check. Control
    // routes never reach AudioProcessorGraph's render order at all (see
    // ModulationRouter — they're a flat read-atomics/write-atomics pass
    // each block, not a graph connection), so a "cycle" here (e.g. one LFO
    // modulating a second LFO's rate and vice versa) is just a harmless,
    // one-block-delayed feedback loop, not the silent-substitution hazard
    // §4.2's check exists to prevent for a real audio cycle.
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

    // A cable into a Math node's input starts at full depth, passing the
    // signal through unchanged: that input exists only to be fed, so the
    // usual inert-at-0 start would just look broken. See MathProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::Math && MathProcessor::isInputParamId (toPort))
        edge.amount = 1.0f;

    // Same for a Mod Clips input, see AudioSwitchProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::ModSwitch)
        if (const auto* inPort = findPort (toIt->second, toPort, PortDirection::In);
            inPort != nullptr && isSwitchableAudioSwitchInputPort (*inPort))
            edge.amount = 1.0f;

    // Same for a Noise node's Sample In, see NoiseModulatorProcessor.h.
    if (isControlEdge && toIt->second.kind == NodeKind::NoiseModulator
        && toPort == NoiseModulatorProcessor::sampleInPortId)
        edge.amount = 1.0f;

    // A cable into a Tunnel In is a pass-through leg: the depth that counts
    // sits on the cable leaving the Tunnel Out. Full depth here keeps the
    // stored value honest; republishModulationRoutes never reads it.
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

    // See connect()'s identical DESIGN NOTE for why a Control edge is
    // exempt from the cycle check.
    const auto* outPortForKind = findPort (fromIt->second, fromPort, PortDirection::Out);
    const bool isControlEdge = outPortForKind != nullptr && outPortForKind->kind == PortKind::Control;

    // skipCycleCheck: a batch restore (ProjectState::loadInto) defers the
    // whole cycle check to one post-hoc pass instead of a full
    // adjacency-rebuild-plus-Tarjan run per restored edge - see
    // rejectIllegalCyclesAfterBatchRestore()'s own comment.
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
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below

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

    // Tarjan's SCC won't flag a size-1 component as a component (see
    // wouldCreateInvalidCycle's own comment) - a self-loop on any
    // non-FeedbackDelay, non-Control-source node is always illegal.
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

    // DESIGN NOTE, only the closing edge goes: per illegal loop, the cable
    // restored last (the highest EdgeId, ids being monotonic) is the one
    // that closed it, as connect() would have refused it. Removing it from
    // each illegal component and re-running until none is left keeps every
    // other cable of the project, and the same file always loses the same
    // edges. The finder leaves Control edges and cycle breakers out (see its
    // DESIGN NOTE), so every component of size > 1 is an illegal loop, and
    // every candidate below lies on one of its cycles: each pass breaks at
    // least one, so this ends.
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
                if (members.count (edge.fromNode) != 0 && members.count (edge.toNode) != 0 && ! isControlEdgeSource (edge)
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

    // Find which of this node's edges the *new* port list would orphan
    // (e.g. one that landed on a bus that just got disabled) and unwire
    // them now, while it->second.ports still holds the *old* list —
    // unwireLiveConnection/audioChannelRangeForPort compute the live
    // channel range to remove straight from the descriptor, so that has to
    // happen before the swap below, not after.
    auto portExists = [&ports] (PortId portId, PortDirection direction)
    {
        for (const auto& p : ports)
            if (p.id == portId && p.direction == direction)
                return true;
        return false;
    };

    std::vector<EdgeId> orphaned;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode != id && edge.toNode != id)
            continue;

        const bool stillValid =
            (edge.fromNode != id || portExists (edge.fromPort, PortDirection::Out))
            && (edge.toNode != id || portExists (edge.toPort, PortDirection::In));

        if (! stillValid)
        {
            unwireLiveConnection (edge);
            orphaned.push_back (edgeId);
        }
    }

    it->second.ports = std::move (ports);
    it->second.pluginInputBuses = std::move (buses);

    // Same "don't leave dangling metadata" precedent removeNode() already
    // established for a removed node.
    for (const auto edgeId : orphaned)
        edges.erase (edgeId);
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
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below

    // Only a live plugin node can be kept: every other kind is cheap to
    // rebuild and may own hidden helper graph nodes (FeedbackDelay capture,
    // MidiSwitch inputs, ...) that this would otherwise have to track.
    std::vector<juce::AudioProcessorGraph::NodeID> keptGraphIds;
    for (const auto id : keepLiveNodeIds)
    {
        const auto it = descriptors.find (id);
        if (it != descriptors.end() && it->second.kind == NodeKind::PluginInstance
            && graph.getNodeForId (toGraphNodeId (id)) != nullptr)
            keptGraphIds.push_back (toGraphNodeId (id));
    }

    // A kept plugin survives with its sound engine intact, so what its MIDI
    // cables held down must be released, or it hangs if the rebuild does
    // not restore that cable. Everything else is destroyed anyway.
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

        // Every edge runs through its own tap node, so removing the taps
        // above already dropped the kept nodes' connections. Belt and braces
        // for any direct connection between two kept nodes.
        for (const auto graphId : keptGraphIds)
            graph.disconnectNode (graphId);
    }

    // The old release nodes went with everything else.
    midiReleases.clear();
    for (const auto& [held, receiver] : keptReleases)
        startMidiRelease (held, receiver);

    graph.getRenderer().clearAudioThreadOnly();
    descriptors.clear();
    edges.clear();
    edgeTaps.clear();
    liveTunnelLinks.clear();   // their graph nodes are gone with everything else
    freezePlayerSources.clear();   // likewise the freeze players and any capture
    nextEdgeId = 1;
    refreshMaxPassLength();

    // At this exact point there are zero edges/descriptors, so this
    // naturally republishes an empty route table - ProjectState::loadInto()
    // (the only caller) then rebuilds it incrementally as it calls addNode/
    // restoreEdge for whatever the tree actually holds. Deliberately does
    // NOT touch router's own base/source-value cell maps - see
    // ModulationRouter's class comment for why those are never pruned; a
    // reload restores the same NodeIds (persisted, never reassigned), so a
    // cell from before this clear() is exactly the cell a route rebuilt
    // after it should keep using.
    republishModulationRoutes();
}

} // namespace loom
