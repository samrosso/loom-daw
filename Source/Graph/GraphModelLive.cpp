// The live AudioProcessorGraph side of GraphModel: adding processors,
// resolving endpoints and modulation targets, wiring and unwiring
// connections, edge taps and latency.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/FeedbackDelayProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/LevelTapProcessor.h"
#include "../Nodes/MidiReleaseProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/MidiSplitterProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/ArpeggiatorProcessor.h"
#include "../Nodes/GateProcessor.h"
#include "../Nodes/KeyInputNode.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <functional>
#include <unordered_set>

namespace loom
{
using namespace graphmodel_detail;


void GraphModel::addLiveNode (const NodeDescriptor& descriptor)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below
    if (descriptor.kind == NodeKind::FeedbackDelay)
    {
        addLiveFeedbackDelayNode (descriptor.id);
        return;
    }

    if (descriptor.kind == NodeKind::Resampler)
    {
        addLiveResamplerNode (descriptor.id);

        // Restores both freshly-built processors' state from the
        // descriptor about to be recorded for it - same rationale as the
        // generic ParameterizedNode restore loop below (undo/redo/
        // project-load must not silently reset a Resampler's Arm/Input
        // Gain/Snap/Play Gain/Start Offset/Loop back to constructor
        // defaults). Safe to push every param at both processors — see
        // ResamplerProcessor.h's own class comment for why their id
        // ranges are disjoint.
        if (auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (getLiveProcessor (descriptor.id)))
            for (const auto& param : descriptor.params)
                capture->setParamValue (param.id, param.defaultValue);

        if (auto* playback = dynamic_cast<ResamplerPlaybackProcessor*> (getResamplerPlaybackProcessor (descriptor.id)))
            for (const auto& param : descriptor.params)
                playback->setParamValue (param.id, param.defaultValue);

        return;
    }

    if (descriptor.kind == NodeKind::MidiSwitch)
    {
        addLiveMidiSwitchNode (descriptor);

        // Restores a freshly-built MidiSwitchOutputProcessor's schedule from
        // the descriptor that's about to be recorded for it - same
        // rationale as the generic ParameterizedNode restore loop below
        // (undo/redo/project-load must not silently reset a MidiSwitch node
        // back to Manual/empty). Mode/grid params are read straight off the
        // descriptor's own ParamDescriptors (see ProjectController::
        // buildDescriptor's NodeKind::MidiSwitch case) rather than a
        // bespoke pair of fields, matching the plan's "Mode/Grid ride as
        // ordinary stepped params" decision.
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (getLiveProcessor (descriptor.id)))
        {
            MidiSwitchMode mode = MidiSwitchMode::Manual;
            for (const auto& param : descriptor.params)
                if (param.id == MidiSwitchOutputProcessor::modeParamId)
                    mode = static_cast<MidiSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (param.defaultValue))));

            const auto [gridNumerator, gridDenominator] = midiSwitchGridFractionFromParams (descriptor.params);

            std::vector<PortId> inputPorts;
            for (const auto& port : descriptor.ports)
                if (isSwitchableMidiSwitchInputPort (port))
                    inputPorts.push_back (port.id);

            std::vector<MidiSwitchRotationStep> rotation (descriptor.midiSwitchRotation.begin(), descriptor.midiSwitchRotation.end());
            std::vector<MidiSwitchInputWeight> weights (descriptor.midiSwitchWeights.begin(), descriptor.midiSwitchWeights.end());

            midiSwitch->setSwitchState (mode, gridNumerator, gridDenominator, rotation, weights, inputPorts);

            if (descriptor.midiSwitchQueuedInput.has_value())
                midiSwitch->queueInput (*descriptor.midiSwitchQueuedInput);
        }

        return;
    }

    if (descriptor.kind == NodeKind::ButtonMacro)
    {
        addLiveButtonMacroNode (descriptor);
        return;
    }

    // Every other kind: one live processor built by its registry entry
    // (Source/Nodes/<Kind>Traits.cpp). No createProcessor hook means no live
    // processor at all (Group, Note) - metadata only, no DSP.
    const auto& traits = nodeKindTraits (descriptor.kind);
    if (traits.createProcessor == nullptr)
        return;

    auto processor = traits.createProcessor (descriptor);
    if (processor == nullptr)
        return;

    auto* rawProcessor = processor.get();

    // juce::AudioProcessorGraph::addNode() rejects an id that is already in
    // the graph by DESTROYING the processor it was handed and returning
    // nullptr (see its own Nodes::addNode()), so `rawProcessor` would dangle
    // for every dynamic_cast/setParamValue() below. With jassert compiled
    // out - i.e. every Release build the user actually runs - that is a
    // silent access violation the moment a project carrying two <Node>
    // children under one id is opened. ProjectState::fromXmlString() now
    // drops such duplicates before they ever reach here, so this is defence
    // in depth rather than the primary guard; it is cheap, and the
    // alternative failure mode is the whole app vanishing with no message.
    if (graph.addNode (std::move (processor), toGraphNodeId (descriptor.id)) == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::addLiveNode: refusing to add a second live node under id "
                                  + juce::String (descriptor.id) + " - ignoring the duplicate");
        return;
    }

    // M10: restores a freshly-built native processor's state from the
    // descriptor that's about to be recorded for it. Without this,
    // undo/redo/project-load (ProjectState::loadInto -> addNode -> here)
    // silently reset every native node to its processor's hardcoded
    // constructor default instead of whatever was actually saved -
    // GraphModel::setParam (a live user edit) was the only thing that ever
    // pushed a value into a ParameterizedNode; ProjectPersistenceTests.cpp
    // only ever checked the restored *descriptor* value, not the live DSP
    // output, for a native node, which is how this went unnoticed until a
    // PianoRoll node's pattern needed the exact same restore step.
    if (auto* parameterized = dynamic_cast<ParameterizedNode*> (rawProcessor))
        for (const auto& param : descriptor.params)
            parameterized->setParamValue (param.id, param.defaultValue);

    // The kind's own non-param state: patterns, drawn curves, ModulationRouter
    // output cells, switch schedules.
    if (traits.restoreLiveState != nullptr)
        traits.restoreLiveState (*rawProcessor, descriptor, router);

    if (descriptor.kind == NodeKind::ScaleFit)
        if (auto* scaleFit = dynamic_cast<ScaleFitProcessor*> (rawProcessor))
            addLiveScaleFitSideInputs (descriptor, *scaleFit);

    if (descriptor.kind == NodeKind::MidiSplitter)
        if (auto* splitter = dynamic_cast<MidiSplitterProcessor*> (rawProcessor))
            for (const auto& port : descriptor.ports)
                if (MidiSplitterProcessor::isOutputPort (port))
                    addLiveMidiSplitterOutput (descriptor.id, port.id, *splitter);

    // Edges restored before this processor existed found nothing to tell.
    refreshKeyInputWired (descriptor.id);
}

void GraphModel::refreshKeyInputWired (NodeId nodeId, EdgeId ignoring)
{
    auto* keyNode = dynamic_cast<KeyInputNode*> (getLiveProcessor (nodeId));
    if (keyNode == nullptr)
        return;

    const auto port = keyNode->keyInputPortId();
    const bool wired = std::any_of (edges.begin(), edges.end(), [&] (const auto& entry)
    {
        const auto& edge = entry.second;
        return entry.first != ignoring && edge.toNode == nodeId && edge.toPort == port;
    });

    keyNode->setKeyInputWired (wired);
}

void GraphModel::addLiveScaleFitSideInputs (const NodeDescriptor& descriptor, ScaleFitProcessor& scaleFit)
{
    // See ScaleFitSideInputs (ScaleFitProcessor.h) for why Key and Chord
    // live on hidden nodes. The eventless connection into the main node is
    // what makes each one render first within a block, the same ordering
    // trick addLiveMidiSwitchNode uses.
    const auto mainGraphId = toGraphNodeId (descriptor.id);

    for (const auto& port : descriptor.ports)
    {
        if (port.kind != PortKind::Midi || port.direction != PortDirection::In)
            continue;

        const int input = ScaleFitProcessor::sideInputForPort (port.id);
        if (input < 0)
            continue;

        const auto sideGraphId = toScaleFitSideInputGraphNodeId (descriptor.id, port.id);
        auto processor = std::make_unique<ScaleFitSideInputProcessor> (scaleFit.getSideInputs(),
                                                                         static_cast<ScaleFitSideInputs::Input> (input));
        if (graph.addNode (std::move (processor), sideGraphId) == nullptr)
            continue;

        graph.addConnection ({ { sideGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                { mainGraphId, juce::AudioProcessorGraph::midiChannelIndex } });
    }
}

void GraphModel::addLiveMidiSplitterOutput (NodeId id, PortId outputPortId, MidiSplitterProcessor& splitter)
{
    // See MidiSplitterProcessor.h for why each output is its own hidden
    // graph node. Port N reads buffer N - 1. The eventless connection from
    // the main node is what makes the output render after the routing
    // within a pass, the ScaleFit/MidiSwitch ordering trick turned around.
    const auto index = (int) outputPortId - 1;
    if (index < 0 || index >= MidiSplitterProcessor::maxOutputs)
        return;   // defensive only: GraphModel never mints an output port outside 1..maxOutputs

    const auto mainGraphId = toGraphNodeId (id);
    const auto outputGraphId = toMidiSplitterOutputGraphNodeId (id, outputPortId);

    // A leftover node here would read another processor's buffers.
    graph.removeNode (outputGraphId);
    if (graph.addNode (std::make_unique<MidiSplitterOutputProcessor> (splitter.getOutputs(), index), outputGraphId) == nullptr)
        return;

    graph.addConnection ({ { mainGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                            { outputGraphId, juce::AudioProcessorGraph::midiChannelIndex } });

    // The count is the highest output wired so far. addLiveNode visits ports
    // in order and addMidiSplitterOutput only ever appends, so this ends at
    // the declared count.
    splitter.setOutputCount (std::max (splitter.getOutputCount(), index + 1));
}

void GraphModel::addLiveFeedbackDelayNode (NodeId id)
{
    // See Source/Nodes/FeedbackDelayProcessor.h for why one logical
    // FeedbackDelay node is backed by two real graph nodes rather than one.
    auto state = std::make_shared<FeedbackDelayState>();

    const auto tap = graph.addNode (std::make_unique<FeedbackDelayTapProcessor> (state), toGraphNodeId (id));
    const auto capture = graph.addNode (std::make_unique<FeedbackDelayCaptureProcessor> (state),
                                         toFeedbackDelayCaptureGraphNodeId (id));

    // Same already-used-id rejection addLiveNode() guards against, just
    // reached through two nodes instead of one - the addConnection() below
    // would dereference a null Node::Ptr.
    if (tap == nullptr || capture == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::addLiveFeedbackDelayNode: refusing to add a second live node under id "
                                  + juce::String (id) + " - ignoring the duplicate");
        return;
    }

    // Ordering-only MIDI connection carrying no real events: forces JUCE's
    // scheduler to always run the tap (emit last block's capture) before the
    // capture (store this block's input) within one processBlock() call,
    // even when nothing else in the graph creates that dependency for us.
    graph.addConnection ({ { tap->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                            { capture->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
}

void GraphModel::addLiveResamplerNode (NodeId id)
{
    // See Source/Nodes/ResamplerProcessor.h for the full rationale. Unlike
    // addLiveFeedbackDelayNode just above, deliberately NO ordering
    // connection is added between the two halves - see this method's own
    // header comment.
    auto state = std::make_shared<ResamplerState>();

    graph.addNode (std::make_unique<ResamplerCaptureProcessor> (state), toGraphNodeId (id));
    graph.addNode (std::make_unique<ResamplerPlaybackProcessor> (state), toResamplerPlaybackGraphNodeId (id));
}

void GraphModel::addLiveMidiSwitchNode (const NodeDescriptor& descriptor)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below
    // See Source/Nodes/MidiSwitchProcessor.h for why one logical MidiSwitch
    // node is backed by several real graph nodes sharing state via
    // std::shared_ptr rather than one. The real MIDI payload always travels
    // through that shared state, never through a real graph connection - but
    // AudioProcessorGraph still needs an eventless ordering connection from
    // each input processor into the output processor (same
    // FeedbackDelayTapProcessor -> FeedbackDelayCaptureProcessor precedent
    // addLiveFeedbackDelayNode above already uses), or their relative
    // render order within one block is unspecified and the output processor
    // can run before any input has published this block's MIDI yet - a real
    // bug runMidiSwitchWiringTest caught (see MidiSwitchOutputProcessor::
    // acceptsMidi()'s own comment for the full story).
    auto state = std::make_shared<MidiSwitchState>();

    const auto outputGraphId = toGraphNodeId (descriptor.id);

    std::vector<juce::AudioProcessorGraph::NodeID> inputGraphIds;

    for (const auto& port : descriptor.ports)
    {
        if (port.kind != PortKind::Midi || port.direction != PortDirection::In)
            continue;

        const auto inputGraphId = toMidiSwitchInputGraphNodeId (descriptor.id, port.id);

        if (port.id == MidiSwitchOutputProcessor::triggerInPortId)
        {
            // Trigger mode's own external advance signal - captured by the
            // same MidiSwitchInputProcessor machinery as a numbered input,
            // just publishing into the shared state's dedicated triggerSlot
            // instead of one of inputSlots (see that class's own comment).
            graph.addNode (std::make_unique<MidiSwitchInputProcessor> (state, -1, true), inputGraphId);
            inputGraphIds.push_back (inputGraphId);
            continue;
        }

        const auto slotIndex = static_cast<int> (port.id) - 1;
        if (slotIndex < 0 || slotIndex >= MidiSwitchState::maxInputs)
            continue;   // defensive only - ProjectController/GraphModel never mint an input port id outside this range

        graph.addNode (std::make_unique<MidiSwitchInputProcessor> (state, slotIndex), inputGraphId);
        inputGraphIds.push_back (inputGraphId);
    }

    // The output node must exist before addConnection() can reference it -
    // added here, after every input node, but before the ordering
    // connections below (which need both ends already present).
    graph.addNode (std::make_unique<MidiSwitchOutputProcessor> (state, MidiSwitchState::maxInputs), outputGraphId);

    for (const auto& inputGraphId : inputGraphIds)
        graph.addConnection ({ { inputGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                { outputGraphId, juce::AudioProcessorGraph::midiChannelIndex } });
}

void GraphModel::addLiveButtonMacroNode (const NodeDescriptor& descriptor)
{
    // See ButtonMacroButtonProcessor.h for why one logical ButtonMacro node
    // is backed by several real graph nodes, one per button, with NO shared
    // state at all between them — unlike addLiveMidiSwitchNode just above,
    // there is no arbiter to construct and no ordering connection to wire:
    // every button's Control Out/Midi Out are independent of every other
    // button's, always.
    for (const auto& button : descriptor.buttonMacroButtons)
    {
        auto processor = std::make_unique<ButtonMacroButtonProcessor>();

        if (const auto* controlPort = findPort (descriptor, ButtonMacroButtonProcessor::controlOutPortId (button.id),
                                                PortDirection::Out))
            processor->setOutputCell (router.getOrCreateSourceValueCell (descriptor.id, controlPort->id));

        graph.addNode (std::move (processor), toButtonMacroButtonGraphNodeId (descriptor.id, button.id));
    }
}

LevelTapProcessor* GraphModel::ensureEdgeTap (EdgeId edgeId, PortKind kind, int numChannels, bool truePeakEnabled)
{
    const auto tapId = toEdgeTapGraphNodeId (edgeId);

    // Already wired once and still live — e.g. addPluginNode/
    // replaceLiveProcessor re-invoking wireLiveConnection on every edge
    // touching a node whose live processor just got swapped. Reuse rather
    // than re-add: AudioProcessorGraph::addNode() under an id already in the
    // graph would just be a second, orphaned attempt.
    if (auto* node = graph.getNodeForId (tapId))
        return dynamic_cast<LevelTapProcessor*> (node->getProcessor());

    auto tap = std::make_unique<LevelTapProcessor> (
        kind == PortKind::Midi ? LevelTapProcessor::Mode::Midi : LevelTapProcessor::Mode::Audio, numChannels,
        truePeakEnabled);
    auto* raw = tap.get();
    graph.addNode (std::move (tap), tapId);
    edgeTaps[edgeId] = raw;
    return raw;
}

std::optional<juce::AudioProcessorGraph::NodeID> GraphModel::liveReceiverOf (const Edge& edge) const
{
    if (const auto to = resolveLiveEndpoint (edge.toNode, edge.toPort, PortDirection::In))
        return to->graphNodeId;
    return std::nullopt;
}

void GraphModel::startMidiRelease (std::shared_ptr<const MidiHeldNotes> held, juce::AudioProcessorGraph::NodeID receiver)
{
    if (held == nullptr || graph.getNodeForId (receiver) == nullptr)
        return;

    const auto renderBatch = batchLiveGraphChanges();
    const auto releaseId = toMidiReleaseGraphNodeId (nextMidiReleaseSerial++);
    graph.removeNode (releaseId);   // only after a 16-million wrap, and only if it never retired

    auto processor = std::make_unique<MidiReleaseProcessor> (std::move (held));
    auto* raw = processor.get();
    if (graph.addNode (std::move (processor), releaseId) == nullptr)
        return;

    graph.addConnection ({ { releaseId, juce::AudioProcessorGraph::midiChannelIndex },
                            { receiver, juce::AudioProcessorGraph::midiChannelIndex } });
    midiReleases.push_back ({ releaseId, raw, juce::Time::getMillisecondCounter() });
}

void GraphModel::releaseMidiEdgeReceiver (const Edge& edge)
{
    const auto tapIt = edgeTaps.find (edge.id);
    if (tapIt == edgeTaps.end() || ! tapIt->second->isMidi())
        return;

    if (const auto receiver = liveReceiverOf (edge))
        startMidiRelease (tapIt->second->getHeldNotes(), *receiver);
}

void GraphModel::retireFinishedMidiReleases()
{
    if (midiReleases.empty())
        return;

    // A release waits for the audio thread to render it once. With no audio
    // running there is nothing sounding to release, so give up after a while
    // rather than keep the node forever.
    constexpr juce::uint32 giveUpMs = 3000;
    const auto now = juce::Time::getMillisecondCounter();

    const auto renderBatch = batchLiveGraphChanges();
    midiReleases.erase (std::remove_if (midiReleases.begin(), midiReleases.end(),
                                        [&] (const PendingMidiRelease& r)
                                        {
                                            const bool done = graph.getNodeForId (r.graphId) == nullptr
                                                              || r.processor->isFinished()
                                                              || now - r.startedMs > giveUpMs;
                                            if (done)
                                                graph.removeNode (r.graphId);
                                            return done;
                                        }),
                        midiReleases.end());
}

std::optional<GraphModel::ResolvedEndpoint> GraphModel::resolveLiveEndpoint (NodeId nodeId, PortId portId,
                                                                              PortDirection direction) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return std::nullopt;

    const auto& desc = it->second;

    // An edge landing on a FeedbackDelay node's "in" port is wired to its
    // hidden capture half, not the tap that toGraphNodeId would otherwise
    // resolve to — see addLiveFeedbackDelayNode. Same descriptor/port/
    // direction either way; only the live graph node id changes.
    if (desc.kind == NodeKind::FeedbackDelay && direction == PortDirection::In)
        return ResolvedEndpoint { toFeedbackDelayCaptureGraphNodeId (nodeId), &desc, portId, direction };

    // Resampler node design: only the single Audio In port (an Audio-kind,
    // In-direction port) resolves to the node's ordinary graph id, which
    // addLiveResamplerNode constructs as the CAPTURE processor. Both other
    // ports - Audio Out and Trigger In (a Midi-kind In-direction port) -
    // belong to the hidden PLAYBACK processor instead. See
    // GraphModel.h's own toResamplerPlaybackGraphNodeId comment for why
    // it's playback, not capture, that needs the explicit redirect here
    // (the reverse of FeedbackDelay's tap/capture split above).
    if (desc.kind == NodeKind::Resampler)
    {
        const auto* portDesc = findPort (desc, portId, direction);
        const bool isCaptureAudioIn = portDesc != nullptr && portDesc->kind == PortKind::Audio
                                       && direction == PortDirection::In;
        if (! isCaptureAudioIn)
            return ResolvedEndpoint { toResamplerPlaybackGraphNodeId (nodeId), &desc, portId, direction };
    }

    // An edge landing on one of a MidiSwitch node's Midi-In ports resolves
    // to that specific input's own hidden MidiSwitchInputProcessor node,
    // not the switcher's single ordinary graph node (which is the
    // MidiSwitchOutputProcessor, an Out-direction-only destination for
    // exactly this reason) — see MidiSwitchProcessor.h's own class comment.
    // The Out-direction "MIDI Out" port resolves normally, straight through
    // to the fallback at the bottom of this function.
    if (desc.kind == NodeKind::MidiSwitch && direction == PortDirection::In)
        return ResolvedEndpoint { toMidiSwitchInputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // ScaleFit's Key/Chord ports land on their own hidden side-input node
    // (addLiveScaleFitSideInputs). MIDI In and MIDI Out resolve normally.
    if (desc.kind == NodeKind::ScaleFit && direction == PortDirection::In
        && ScaleFitProcessor::sideInputForPort (portId) >= 0)
        return ResolvedEndpoint { toScaleFitSideInputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // A MIDI Splitter's outputs each live on their own hidden node
    // (addLiveMidiSplitterOutput). MIDI In resolves normally.
    if (desc.kind == NodeKind::MidiSplitter && direction == PortDirection::Out)
        return ResolvedEndpoint { toMidiSplitterOutputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // An edge landing on EITHER of a ButtonMacro button's two ports (Control
    // Out or Midi Out) resolves to that specific button's own hidden
    // ButtonMacroButtonProcessor node — unlike MidiSwitch just above, there
    // is no "ordinary" graph node for a ButtonMacro node at all (see
    // addLiveButtonMacroNode), so this applies regardless of `direction`: a
    // ButtonMacro node declares only Out-direction ports, all of them
    // button-owned, with nothing left to fall through to the generic
    // toGraphNodeId(nodeId) case at the bottom of this function.
    if (desc.kind == NodeKind::ButtonMacro)
    {
        const auto buttonId = ButtonMacroButtonProcessor::buttonIdForPort (portId);
        return ResolvedEndpoint { toButtonMacroButtonGraphNodeId (nodeId, buttonId), &desc, portId, direction };
    }

    // A Group node has no live processor of its own (see
    // NodeKindTraits::createProcessor) — any edge landing on one of its mirrored
    // ports actually belongs to whichever direct member is its GroupInput
    // (for the Group's In-direction ports) or GroupOutput (for its
    // Out-direction ports) and itself declares a port with the same id —
    // see NodeKind::Group's own comment in GraphTypes.h. The real child
    // port's OWN declared direction is always the opposite of the Group's
    // mirrored one (In on Group <-> Out on GroupInput; Out on Group <->
    // In on GroupOutput), which is why the returned ResolvedEndpoint's
    // `direction` differs from the `direction` this was queried with —
    // audioChannelRangeForPort needs the real, resolved direction.
    if (desc.kind == NodeKind::Group)
    {
        const auto childKind = direction == PortDirection::In ? NodeKind::GroupInput : NodeKind::GroupOutput;
        const auto childPortDirection = direction == PortDirection::In ? PortDirection::Out : PortDirection::In;

        for (const auto& [childId, childDesc] : descriptors)
        {
            if (childDesc.parentGroupId != nodeId || childDesc.kind != childKind)
                continue;

            for (const auto& p : childDesc.ports)
                if (p.id == portId && p.direction == childPortDirection)
                    return ResolvedEndpoint { toGraphNodeId (childId), &childDesc, portId, childPortDirection };
        }

        return std::nullopt;
    }

    return ResolvedEndpoint { toGraphNodeId (nodeId), &desc, portId, direction };
}

std::optional<GraphModel::ResolvedModulationTarget> GraphModel::resolveModulationTarget (NodeId nodeId,
                                                                                           PortId toPort) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return std::nullopt;

    const auto& desc = it->second;

    // toPort is always a genuine PortId here (an edge's toPort, matching
    // every OTHER caller's convention throughout this codebase - e.g.
    // wireLiveConnection/resolveLiveEndpoint) - a Group's exposed-param
    // mirror is looked up by which mirror's OWN mappedControlPort equals
    // toPort, never by matching toPort against a param's id directly (the
    // two are independent numbering spaces - see setControlTarget's
    // "maxPortId + 1" minting). This mirrors the trivial/non-Group case
    // just below, which resolves the very same way.
    //
    // Surface 1: an exposed-param mirror (the "grp" button) whose OWN
    // Control-In port (minted by a separate setControlTarget call against
    // the mirror's own param id - see setGroupParamExposed's own comment
    // on why a mirror always starts un-mapped) is what toPort names here.
    // Hands off to resolveModulationTargetParam - a mirror's
    // groupExposedFromNode/Param already names the real source's (node,
    // PARAM) pair directly, not something reached via a further port
    // lookup, so this must NOT recurse back into resolveModulationTarget
    // itself (which expects a PORT id as its second argument, a different
    // numbering space - see setControlTarget's "maxPortId + 1" minting).
    for (const auto& p : desc.params)
    {
        if (! p.mappedControlPort.has_value() || *p.mappedControlPort != toPort || ! p.groupExposedFromNode.has_value())
            continue;

        return resolveModulationTargetParam (*p.groupExposedFromNode, *p.groupExposedFromParam);
    }

    // The ordinary, non-Group, non-mirror case (the overwhelming majority
    // of every Control edge in this codebase): resolve toPort to whichever
    // of this node's OWN params has it as their mappedControlPort - the
    // same lookup republishModulationRoutes always did before this
    // function existed, just factored out here so both the trivial case
    // and every Group-redirect case above share one return shape
    // (ResolvedModulationTarget::paramId, always a genuine param id, never
    // a port id).
    if (desc.kind != NodeKind::Group)
    {
        for (const auto& p : desc.params)
            if (p.mappedControlPort.has_value() && *p.mappedControlPort == toPort)
                return ResolvedModulationTarget { nodeId, p.id };

        return std::nullopt;
    }

    // Surface 2: a Control-kind boundary port mirrored from a GroupInput
    // child (see addGroupPortToTree) — toPort is a genuine PortId here, no
    // param involved. The real target is whatever's wired FROM GroupInput's
    // matching Out-direction port TO something inside the group; chase
    // through that inner edge the same way, recursing in case the inner
    // target is itself a Group (further nesting).
    for (const auto& [childId, childDesc] : descriptors)
    {
        if (childDesc.parentGroupId != nodeId || childDesc.kind != NodeKind::GroupInput)
            continue;

        const bool hasMatchingPort = std::any_of (childDesc.ports.begin(), childDesc.ports.end(),
                                                   [toPort] (const PortDescriptor& p)
                                                   { return p.id == toPort && p.direction == PortDirection::Out; });
        if (! hasMatchingPort)
            return std::nullopt;

        for (const auto& [edgeId, innerEdge] : edges)
            if (innerEdge.fromNode == childId && innerEdge.fromPort == toPort)
                return resolveModulationTarget (innerEdge.toNode, innerEdge.toPort);

        return std::nullopt;   // boundary port exists but nothing inside consumes it yet
    }

    return std::nullopt;
}

GraphModel::ResolvedModulationTarget GraphModel::resolveModulationTargetParam (NodeId nodeId, uint32_t paramId) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return { nodeId, paramId };   // unknown node - caller's own graph.getNodeForId lookup will fail harmlessly

    for (const auto& p : it->second.params)
    {
        if (p.id != paramId || ! p.groupExposedFromNode.has_value())
            continue;

        // paramId itself names a mirror at this level (nested exposure,
        // one Group's own mirror re-exposed to an outer one) - keep
        // chasing with the SAME param-id semantics, not resolveModulationTarget's
        // port-id ones.
        return resolveModulationTargetParam (*p.groupExposedFromNode, *p.groupExposedFromParam);
    }

    return { nodeId, paramId };   // a real, non-mirror param - resolves to itself
}

std::optional<GraphModel::ResolvedModulationSource> GraphModel::resolveModulationSource (NodeId nodeId,
                                                                                           PortId fromPort) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return std::nullopt;

    const auto& desc = it->second;

    if (desc.kind != NodeKind::Group)
        return ResolvedModulationSource { nodeId, fromPort };

    // A Control-kind boundary port mirrored from a GroupOutput child — the
    // real source is whatever's wired FROM something inside the group TO
    // GroupOutput's matching In-direction port; chase through that inner
    // edge, recursing in case the inner source is itself a Group.
    for (const auto& [childId, childDesc] : descriptors)
    {
        if (childDesc.parentGroupId != nodeId || childDesc.kind != NodeKind::GroupOutput)
            continue;

        const bool hasMatchingPort = std::any_of (childDesc.ports.begin(), childDesc.ports.end(),
                                                   [fromPort] (const PortDescriptor& p)
                                                   { return p.id == fromPort && p.direction == PortDirection::In; });
        if (! hasMatchingPort)
            return std::nullopt;

        for (const auto& [edgeId, innerEdge] : edges)
            if (innerEdge.toNode == childId && innerEdge.toPort == fromPort)
                return resolveModulationSource (innerEdge.fromNode, innerEdge.fromPort);

        return std::nullopt;   // boundary port exists but nothing inside feeds it yet
    }

    return std::nullopt;
}

void GraphModel::wireLiveConnection (const Edge& edge)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below

    // Every caller has already recorded `edge` in `edges`.
    refreshKeyInputWired (edge.toNode);

    const auto* fromDesc = getNodeDescriptor (edge.fromNode);
    const auto* toDesc = getNodeDescriptor (edge.toNode);
    if (fromDesc == nullptr || toDesc == nullptr)
        return;

    // True only when this edge's target is an Output node: its meter
    // (OutputNode.tsx, edgeLevelSource) is the one display that reads an
    // edge's true peak. A Meter node shows its own MeterProcessor's true
    // peak instead, so the 4x oversampling here, by far a tap's whole cost
    // (~80x the plain peak/RMS figures), would run for nothing. Every other
    // edge skips it too.
    const bool truePeakEnabled = toDesc->kind == NodeKind::Output;

    const auto* fromPort = findPort (*fromDesc, edge.fromPort, PortDirection::Out);
    const auto* toPort = findPort (*toDesc, edge.toPort, PortDirection::In);
    if (fromPort == nullptr || toPort == nullptr)
        return;

    const auto from = resolveLiveEndpoint (edge.fromNode, edge.fromPort, PortDirection::Out);
    const auto to = resolveLiveEndpoint (edge.toNode, edge.toPort, PortDirection::In);
    if (! from.has_value() || ! to.has_value())
        return;

    // Subgraph freeze: a frozen target's outputs come from its player.
    auto fromNodeId = from->graphNodeId;
    if (const auto it = freezePlayerSources.find (fromNodeId.uid); it != freezePlayerSources.end())
        fromNodeId = toFreezePlayerGraphNodeId (it->second);
    const auto toNodeId = to->graphNodeId;

    // Every live connection routes through a small per-edge LevelTapProcessor
    // (from -> tap -> to) instead of a direct from -> to connection — a
    // transparent pass-through inserted purely so the canvas can visualize
    // what's flowing on this specific wire (see LevelTapProcessor.h and
    // GraphModel::getEdgeLevel). Same "extra graph node, not a graph-level
    // hook" shape FeedbackDelay's tap/capture split already established for
    // a different reason.

    // M10: unlike audio (one AudioProcessorGraph::Connection per channel,
    // via audioChannelRangeForPort below), AudioProcessorGraph models MIDI
    // as a single dedicated pin per node (midiChannelIndex) regardless of
    // how many named Midi ports a NodeDescriptor declares — JUCE merges
    // multiple sources into one pin natively, matching how every node in
    // this project only ever has at most one logical MIDI in/out anyway
    // (a PianoRoll's one "MIDI Out", a plugin's one "MIDI In" — see
    // ProjectController::buildPluginDescriptor/buildDescriptor).
    if (fromPort->kind == PortKind::Midi)
    {
        ensureEdgeTap (edge.id, PortKind::Midi, 0, false);
        const auto tapId = toEdgeTapGraphNodeId (edge.id);

        graph.addConnection ({ { fromNodeId, juce::AudioProcessorGraph::midiChannelIndex },
                                { tapId, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { tapId, juce::AudioProcessorGraph::midiChannelIndex },
                                { toNodeId, juce::AudioProcessorGraph::midiChannelIndex } });

        // No connect-time flush: a splice's torn-down edge releases its
        // receiver exactly (releaseMidiEdgeReceiver), and a CC 123 here
        // would cut notes other cables hold there. See LevelTapProcessor.
        return;
    }

    const auto fromRange = audioChannelRangeForPort (*from->descriptor, from->portId, from->direction);
    const auto toRange = audioChannelRangeForPort (*to->descriptor, to->portId, to->direction);
    if (! fromRange.has_value() || ! toRange.has_value())
        return;

    const auto channelCount = juce::jmin (fromRange->count, toRange->count);
    if (channelCount <= 0)
        return;

    // A source wider than the destination's single channel sums down rather
    // than truncating - juce::AudioProcessorGraph accumulates multiple
    // connections landing on the same destination channel (the same
    // mechanism the Mixer node already relies on to combine multiple
    // channel strips into one shared bus), so this needs no new processing
    // node, only extra addConnection calls into the same tap channel.
    //
    // Gated on the destination port's own explicit PortDescriptor::
    // sumsWiderSources opt-in, NOT inferred from `toRange->count == 1`
    // alone - a first pass at this fix used channel count alone, on the
    // (checked-only-against-the-static-NodeKind-table) premise that FM In
    // was the only 1-channel audio input in the graph. Post-ship review
    // caught the gap: ProjectController::buildPluginAudioPorts derives a
    // hosted plugin's input port channel counts from the plugin's own live
    // JUCE bus layout, so a plugin with a mono main bus (or an enabled mono
    // sidechain) is ALSO a 1-channel audio input port with no approved
    // decision about whether summing vs. truncating is right for it -
    // channel count alone would have silently widened this fix onto an
    // unrelated, already-shipped feature. Which ports opt in is decided in
    // exactly one place, GraphTypes.h's portSumsWiderSources(), shared by
    // ProjectController::buildDescriptor and ProjectState::loadInto -
    // currently just Oscillator's FM In, the one port with an actual
    // approved "sum L+R" decision behind it (the removed spec 2026-08-24-oscillator-fm-design (git history)); every other port, including
    // every dynamically-built plugin port, defaults to false and keeps the
    // existing 1:1 truncation below, unchanged.
    const bool downmixToMono = toRange->count == 1 && fromRange->count > 1 && toPort->sumsWiderSources;
    const int tapChannelCount = downmixToMono ? 1 : channelCount;

    ensureEdgeTap (edge.id, PortKind::Audio, tapChannelCount, truePeakEnabled);
    const auto tapId = toEdgeTapGraphNodeId (edge.id);

    if (downmixToMono)
    {
        for (int ch = 0; ch < fromRange->count; ++ch)
            graph.addConnection ({ { fromNodeId, fromRange->offset + ch }, { tapId, 0 } });
        graph.addConnection ({ { tapId, 0 }, { toNodeId, toRange->offset } });
    }
    else
    {
        for (int ch = 0; ch < channelCount; ++ch)
        {
            graph.addConnection ({ { fromNodeId, fromRange->offset + ch }, { tapId, ch } });
            graph.addConnection ({ { tapId, ch }, { toNodeId, toRange->offset + ch } });
        }
    }
}

void GraphModel::unwireLiveConnection (const Edge& edge)
{
    // MidiSwitch: a note passed through this node stays "sounding" (per
    // MidiSwitchOutputProcessor::soundingPitchOwner) until either a switch
    // to a different input force-releases it, or its own source sends a
    // matching note-off. Tearing down the edge feeding the CURRENTLY
    // active input removes that source without either of those ever
    // happening - reported as "changing input sometimes leaves a stuck
    // note, and removing the link doesn't stop it," because nothing here
    // was watching the link itself going away, only the active port
    // changing (which a bare disconnect/reconnect on the same port never
    // does). Every edge-teardown path (disconnect(), setNodePorts()'s
    // orphan cleanup, node removal) funnels through this one function, so
    // this is the one place the check needs to live.
    if (const auto* toDesc = getNodeDescriptor (edge.toNode);
        toDesc != nullptr && toDesc->kind == NodeKind::MidiSwitch)
    {
        if (const auto* toPort = findPort (*toDesc, edge.toPort, PortDirection::In);
            toPort != nullptr && isSwitchableMidiSwitchInputPort (*toPort))
        {
            if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (getLiveProcessor (edge.toNode)))
                midiSwitch->notifyInputDisconnected (edge.toPort);
        }
    }

    // Same hazard for ScaleFit's Key/Chord: notes held there by the source
    // being cut off would hold the key or chord forever.
    if (const auto* toDesc = getNodeDescriptor (edge.toNode);
        toDesc != nullptr && toDesc->kind == NodeKind::ScaleFit)
        if (auto* scaleFit = dynamic_cast<ScaleFitProcessor*> (getLiveProcessor (edge.toNode)))
            scaleFit->notifySideInputDisconnected (edge.toPort);

    // A key input losing its last cable goes back to self-detection. The
    // edge is still in `edges` here (callers erase it afterwards), so it
    // is skipped explicitly; a caller that rewires it re-sets the flag.
    refreshKeyInputWired (edge.toNode, edge.id);

    // A MIDI cable's receiver gets Note Offs for whatever it still held.
    releaseMidiEdgeReceiver (edge);

    // The tap node inserted by wireLiveConnection carries both connection
    // legs (from->tap, tap->to) — removing it drops both at once and is the
    // edge's whole live footprint, so there's nothing left to unwire
    // directly between fromNode/toNode themselves.
    graph.removeNode (toEdgeTapGraphNodeId (edge.id));
    edgeTaps.erase (edge.id);
}

void GraphModel::syncNodeLatency (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    const auto& traits = nodeKindTraits (it->second.kind);
    if (traits.syncLatency == nullptr)
        return;

    if (auto* processor = getLiveProcessor (id))
        if (traits.syncLatency (*processor))
            graph.rebuild();
}

int GraphModel::getUpstreamAudioLatencySamples (NodeId id) const
{
    if (descriptors.find (id) == descriptors.end())
        return 0;

    // Is `port` an Audio port on `node`, in `direction`? Every edge in a
    // Loom graph connects same-kind ports, so checking either end would do -
    // the destination end is checked here purely because it's the one this
    // walk already has a descriptor for.
    const auto isAudioPort = [this] (NodeId node, PortId port, PortDirection direction)
    {
        const auto it = descriptors.find (node);
        if (it == descriptors.end())
            return false;

        for (const auto& p : it->second.ports)
            if (p.id == port && p.direction == direction)
                return p.kind == PortKind::Audio;

        return false;
    };

    const auto ownLatency = [this] (NodeId node)
    {
        auto* proc = getLiveProcessor (node);
        return proc != nullptr ? juce::jmax (0, proc->getLatencySamples()) : 0;
    };

    // Depth-first longest-path walk, memoized. A node already on the current
    // path (a legal feedback cycle - see GraphTypes.h's
    // nodeKindBreaksFeedbackCycle) contributes nothing and is cut there;
    // without that cut, relaxing around a cycle would keep piling the same
    // chain's latency on top of itself and report a figure several times the
    // real one. A result computed through such a cut is deliberately NOT
    // memoized, since it is only valid for the path it was reached by.
    std::unordered_map<NodeId, int> memo;
    std::unordered_set<NodeId> onPath;

    const std::function<int (NodeId, bool&)> visit = [&] (NodeId node, bool& sawCycle) -> int
    {
        if (onPath.count (node) > 0)
        {
            sawCycle = true;
            return 0;
        }

        if (const auto cached = memo.find (node); cached != memo.end())
            return cached->second;

        onPath.insert (node);

        int best = 0;
        bool cutACycle = false;

        for (const auto& [edgeId, edge] : edges)
        {
            juce::ignoreUnused (edgeId);

            if (edge.toNode != node || ! isAudioPort (node, edge.toPort, PortDirection::In))
                continue;

            bool childCut = false;
            const int upstream = visit (edge.fromNode, childCut);
            cutACycle = cutACycle || childCut;
            best = juce::jmax (best, upstream + ownLatency (edge.fromNode));
        }

        onPath.erase (node);

        if (! cutACycle)
            memo[node] = best;

        sawCycle = cutACycle;
        return best;
    };

    bool cycleCutAtRoot = false;
    return visit (id, cycleCutAtRoot);
}

} // namespace loom
