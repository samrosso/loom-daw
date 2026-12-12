// GraphModel's live AudioProcessorGraph side.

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
#include "../Nodes/ChordProcessor.h"
#include "../Nodes/DrumSynthProcessor.h"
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
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.
    if (descriptor.kind == NodeKind::FeedbackDelay)
    {
        addLiveFeedbackDelayNode (descriptor.id);
        return;
    }

    if (descriptor.kind == NodeKind::Resampler)
    {
        addLiveResamplerNode (descriptor.id);

        // Restore both halves so undo/load keeps settings.
        // Param id ranges are disjoint, so push all.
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

        // Restore the schedule so undo/load keeps it.
        // Mode and Grid are ordinary stepped params.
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

    // Other kinds use their registry createProcessor hook.
    // No hook means metadata only.
    const auto& traits = nodeKindTraits (descriptor.kind);
    if (traits.createProcessor == nullptr)
        return;

    auto processor = traits.createProcessor (descriptor);
    if (processor == nullptr)
        return;

    auto* rawProcessor = processor.get();

    // Undo and load rebuild nodes under existing lanes.
    if (traits.syncLatency != nullptr && hasLatencyAutomation (descriptor.id))
        traits.syncLatency (*rawProcessor, true);

    // addNode() destroys the processor on duplicate ids.
    // Release builds would then crash on the dangling pointer.
    // fromXmlString() already drops duplicates; this is backup.
    if (graph.addNode (std::move (processor), toGraphNodeId (descriptor.id)) == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::addLiveNode: refusing to add a second live node under id "
                                  + juce::String (descriptor.id) + " - ignoring the duplicate");
        return;
    }

    // Restore native state; undo and load come through here.
    // Else nodes silently reset to constructor defaults.
    if (auto* parameterized = dynamic_cast<ParameterizedNode*> (rawProcessor))
        for (const auto& param : descriptor.params)
            parameterized->setParamValue (param.id, param.defaultValue);

    // Non-param state: patterns, curves, cells, schedules.
    if (traits.restoreLiveState != nullptr)
        traits.restoreLiveState (*rawProcessor, descriptor, router);

    if (descriptor.kind == NodeKind::ScaleFit)
        if (auto* scaleFit = dynamic_cast<ScaleFitProcessor*> (rawProcessor))
            addLiveScaleFitSideInputs (descriptor, scaleFit->getSideInputs());

    if (descriptor.kind == NodeKind::Chord)
        if (auto* chordNode = dynamic_cast<ChordProcessor*> (rawProcessor))
            addLiveScaleFitSideInputs (descriptor, chordNode->getSideInputs());

    if (descriptor.kind == NodeKind::DrumSynth)
        if (auto* synth = dynamic_cast<DrumSynthProcessor*> (rawProcessor))
            addLiveDrumSynthChokeInput (descriptor.id, *synth);

    if (descriptor.kind == NodeKind::MidiSplitter)
        if (auto* splitter = dynamic_cast<MidiSplitterProcessor*> (rawProcessor))
            for (const auto& port : descriptor.ports)
                if (MidiSplitterProcessor::isOutputPort (port))
                    addLiveMidiSplitterOutput (descriptor.id, port.id, *splitter);

    // Earlier restored edges found no processor to tell.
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

void GraphModel::addLiveScaleFitSideInputs (const NodeDescriptor& descriptor,
                                            const std::shared_ptr<ScaleFitSideInputs>& sideInputs)
{
    // Key/Chord live on hidden nodes, see ScaleFitSideInputs.
    // The eventless connection makes them render first.
    const auto mainGraphId = toGraphNodeId (descriptor.id);

    for (const auto& port : descriptor.ports)
    {
        if (port.kind != PortKind::Midi || port.direction != PortDirection::In)
            continue;

        const int input = ScaleFitProcessor::sideInputForPort (port.id);
        if (input < 0)
            continue;

        const auto sideGraphId = toScaleFitSideInputGraphNodeId (descriptor.id, port.id);
        auto processor = std::make_unique<ScaleFitSideInputProcessor> (sideInputs,
                                                                         static_cast<ScaleFitSideInputs::Input> (input));
        if (graph.addNode (std::move (processor), sideGraphId) == nullptr)
            continue;

        graph.addConnection ({ { sideGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                { mainGraphId, juce::AudioProcessorGraph::midiChannelIndex } });
    }
}

void GraphModel::addLiveDrumSynthChokeInput (NodeId id, DrumSynthProcessor& synth)
{
    const auto chokeGraphId = toScaleFitSideInputGraphNodeId (id, drumsynth::chokeInPortId);
    graph.removeNode (chokeGraphId);
    if (graph.addNode (std::make_unique<DrumSynthChokeProcessor> (synth.getChokeInput()), chokeGraphId) == nullptr)
        return;

    graph.addConnection ({ { chokeGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                            { toGraphNodeId (id), juce::AudioProcessorGraph::midiChannelIndex } });
}

void GraphModel::addLiveMidiSplitterOutput (NodeId id, PortId outputPortId, MidiSplitterProcessor& splitter)
{
    // One hidden node per output. Port N reads buffer N-1.
    // The eventless connection makes it render after routing.
    const auto index = (int) outputPortId - 1;
    if (index < 0 || index >= MidiSplitterProcessor::maxOutputs)
        return;   // defensive: ports outside 1..maxOutputs are never minted.

    const auto mainGraphId = toGraphNodeId (id);
    const auto outputGraphId = toMidiSplitterOutputGraphNodeId (id, outputPortId);

    // A leftover node would read another processor's buffers.
    graph.removeNode (outputGraphId);
    if (graph.addNode (std::make_unique<MidiSplitterOutputProcessor> (splitter.getOutputs(), index), outputGraphId) == nullptr)
        return;

    graph.addConnection ({ { mainGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                            { outputGraphId, juce::AudioProcessorGraph::midiChannelIndex } });

    // Ports arrive in order, ending at the declared count.
    splitter.setOutputCount (std::max (splitter.getOutputCount(), index + 1));
}

void GraphModel::addLiveFeedbackDelayNode (NodeId id)
{
    // Two real nodes, see FeedbackDelayProcessor.h.
    auto state = std::make_shared<FeedbackDelayState>();

    const auto tap = graph.addNode (std::make_unique<FeedbackDelayTapProcessor> (state), toGraphNodeId (id));
    const auto capture = graph.addNode (std::make_unique<FeedbackDelayCaptureProcessor> (state),
                                         toFeedbackDelayCaptureGraphNodeId (id));

    // Duplicate-id rejection; addConnection would dereference null.
    if (tap == nullptr || capture == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::addLiveFeedbackDelayNode: refusing to add a second live node under id "
                                  + juce::String (id) + " - ignoring the duplicate");
        return;
    }

    // Eventless MIDI link: tap must run before capture.
    graph.addConnection ({ { tap->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                            { capture->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
}

void GraphModel::addLiveResamplerNode (NodeId id)
{
    // Deliberately no ordering connection, see header.
    auto state = std::make_shared<ResamplerState>();

    graph.addNode (std::make_unique<ResamplerCaptureProcessor> (state), toGraphNodeId (id));
    graph.addNode (std::make_unique<ResamplerPlaybackProcessor> (state), toResamplerPlaybackGraphNodeId (id));
}

void GraphModel::addLiveMidiSwitchNode (const NodeDescriptor& descriptor)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.
    // Several nodes share state, see MidiSwitchProcessor.h.
    // Eventless connections force inputs to render first.
    // Without them the output may run too early.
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
            // Trigger input publishes to the dedicated triggerSlot.
            graph.addNode (std::make_unique<MidiSwitchInputProcessor> (state, -1, true), inputGraphId);
            inputGraphIds.push_back (inputGraphId);
            continue;
        }

        const auto slotIndex = static_cast<int> (port.id) - 1;
        if (slotIndex < 0 || slotIndex >= MidiSwitchState::maxInputs)
            continue;   // defensive: input ids are never out of range.

        graph.addNode (std::make_unique<MidiSwitchInputProcessor> (state, slotIndex), inputGraphId);
        inputGraphIds.push_back (inputGraphId);
    }

    // Add the output node before connecting to it.
    graph.addNode (std::make_unique<MidiSwitchOutputProcessor> (state, MidiSwitchState::maxInputs), outputGraphId);

    for (const auto& inputGraphId : inputGraphIds)
        graph.addConnection ({ { inputGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                { outputGraphId, juce::AudioProcessorGraph::midiChannelIndex } });
}

void GraphModel::addLiveButtonMacroNode (const NodeDescriptor& descriptor)
{
    // One independent node per button, no shared state.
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

    // Reuse a live tap; re-adding its id would fail.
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
    graph.removeNode (releaseId);   // only after a 16-million wrap with a stuck release.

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

    // No audio running means nothing to release; give up.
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

    // FeedbackDelay inputs go to the hidden capture half.
    if (desc.kind == NodeKind::FeedbackDelay && direction == PortDirection::In)
        return ResolvedEndpoint { toFeedbackDelayCaptureGraphNodeId (nodeId), &desc, portId, direction };

    // Resampler: only Audio In lands on capture.
    // Audio Out and Trigger In belong to playback.
    if (desc.kind == NodeKind::Resampler)
    {
        const auto* portDesc = findPort (desc, portId, direction);
        const bool isCaptureAudioIn = portDesc != nullptr && portDesc->kind == PortKind::Audio
                                       && direction == PortDirection::In;
        if (! isCaptureAudioIn)
            return ResolvedEndpoint { toResamplerPlaybackGraphNodeId (nodeId), &desc, portId, direction };
    }

    // MidiSwitch inputs go to their hidden input nodes.
    // MIDI Out resolves normally.
    if (desc.kind == NodeKind::MidiSwitch && direction == PortDirection::In)
        return ResolvedEndpoint { toMidiSwitchInputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // ScaleFit Key/Chord use hidden side-input nodes.
    if ((desc.kind == NodeKind::ScaleFit || desc.kind == NodeKind::Chord) && direction == PortDirection::In
        && ScaleFitProcessor::sideInputForPort (portId) >= 0)
        return ResolvedEndpoint { toScaleFitSideInputGraphNodeId (nodeId, portId), &desc, portId, direction };

    if (desc.kind == NodeKind::DrumSynth && direction == PortDirection::In && portId == drumsynth::chokeInPortId)
        return ResolvedEndpoint { toScaleFitSideInputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // MIDI Splitter outputs use hidden nodes.
    if (desc.kind == NodeKind::MidiSplitter && direction == PortDirection::Out)
        return ResolvedEndpoint { toMidiSplitterOutputGraphNodeId (nodeId, portId), &desc, portId, direction };

    // ButtonMacro has no ordinary node, only button nodes.
    // So this applies to both directions.
    if (desc.kind == NodeKind::ButtonMacro)
    {
        const auto buttonId = ButtonMacroButtonProcessor::buttonIdForPort (portId);
        return ResolvedEndpoint { toButtonMacroButtonGraphNodeId (nodeId, buttonId), &desc, portId, direction };
    }

    // Group ports redirect to GroupInput/GroupOutput children.
    // The child port's direction is opposite the Group's.
    // audioChannelRangeForPort needs that resolved direction.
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
                    return ResolvedEndpoint { hasGroupMidiPortNode (childDesc, p) ? toGroupMidiPortGraphNodeId (childId, portId)
                                                                                  : toGraphNodeId (childId),
                                              &childDesc, portId, childPortDirection };
        }

        return std::nullopt;
    }

    if (const auto* portDesc = findPort (desc, portId, direction); portDesc != nullptr && hasGroupMidiPortNode (desc, *portDesc))
        return ResolvedEndpoint { toGroupMidiPortGraphNodeId (nodeId, portId), &desc, portId, direction };

    return ResolvedEndpoint { toGraphNodeId (nodeId), &desc, portId, direction };
}

std::optional<GraphModel::ResolvedModulationTarget> GraphModel::resolveModulationTarget (NodeId nodeId,
                                                                                           PortId toPort) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return std::nullopt;

    const auto& desc = it->second;

    // toPort is a PortId, not a param id.
    //
    // Surface 1: exposed-param mirror with a mapped port.
    // The mirror names the real node and PARAM directly.
    // So don't recurse into resolveModulationTarget, which takes ports.
    for (const auto& p : desc.params)
    {
        if (! p.mappedControlPort.has_value() || *p.mappedControlPort != toPort || ! p.groupExposedFromNode.has_value())
            continue;

        return resolveModulationTargetParam (*p.groupExposedFromNode, *p.groupExposedFromParam);
    }

    // Ordinary case: the param mapped to toPort.
    if (desc.kind != NodeKind::Group)
    {
        for (const auto& p : desc.params)
            if (p.mappedControlPort.has_value() && *p.mappedControlPort == toPort)
                return ResolvedModulationTarget { nodeId, p.id };

        return std::nullopt;
    }

    // Surface 2: a GroupInput boundary port.
    // Chase its inner edges, recursing through nested groups.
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

        return std::nullopt;   // nothing inside consumes the boundary port yet.
    }

    return std::nullopt;
}

GraphModel::ResolvedModulationTarget GraphModel::resolveModulationTargetParam (NodeId nodeId, uint32_t paramId) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return { nodeId, paramId };   // unknown node; the caller's lookup fails harmlessly.

    for (const auto& p : it->second.params)
    {
        if (p.id != paramId || ! p.groupExposedFromNode.has_value())
            continue;

        // Nested exposure: keep chasing with param ids.
        return resolveModulationTargetParam (*p.groupExposedFromNode, *p.groupExposedFromParam);
    }

    return { nodeId, paramId };   // a real param resolves to itself.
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

    // GroupOutput boundary port: chase its inner source.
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

        return std::nullopt;   // nothing inside feeds the boundary port yet.
    }

    return std::nullopt;
}

void GraphModel::wireLiveConnection (const Edge& edge)
{
    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.

    // Every caller has already recorded `edge` in `edges`.
    refreshKeyInputWired (edge.toNode);

    const auto* fromDesc = getNodeDescriptor (edge.fromNode);
    const auto* toDesc = getNodeDescriptor (edge.toNode);
    if (fromDesc == nullptr || toDesc == nullptr)
        return;

    // Only Output meters read true peak.
    // 4x oversampling dominates tap cost, so skip elsewhere.
    const bool truePeakEnabled = toDesc->kind == NodeKind::Output;

    const auto* fromPort = findPort (*fromDesc, edge.fromPort, PortDirection::Out);
    const auto* toPort = findPort (*toDesc, edge.toPort, PortDirection::In);
    if (fromPort == nullptr || toPort == nullptr)
        return;

    const auto from = resolveLiveEndpoint (edge.fromNode, edge.fromPort, PortDirection::Out);
    const auto to = resolveLiveEndpoint (edge.toNode, edge.toPort, PortDirection::In);
    if (! from.has_value() || ! to.has_value())
        return;

    // A frozen target's outputs come from its player.
    auto fromNodeId = from->graphNodeId;
    if (const auto it = freezePlayerSources.find (fromNodeId.uid); it != freezePlayerSources.end())
        fromNodeId = toFreezePlayerGraphNodeId (it->second);
    const auto toNodeId = to->graphNodeId;

    // Each connection passes through a per-edge LevelTapProcessor.

    // MIDI uses one pin per node, merging sources.
    if (fromPort->kind == PortKind::Midi)
    {
        ensureEdgeTap (edge.id, PortKind::Midi, 0, false);
        const auto tapId = toEdgeTapGraphNodeId (edge.id);

        graph.addConnection ({ { fromNodeId, juce::AudioProcessorGraph::midiChannelIndex },
                                { tapId, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { tapId, juce::AudioProcessorGraph::midiChannelIndex },
                                { toNodeId, juce::AudioProcessorGraph::midiChannelIndex } });

        // No connect-time flush: CC 123 would cut others' notes.
        // See LevelTapProcessor.
        return;
    }

    const auto fromRange = audioChannelRangeForPort (*from->descriptor, from->portId, from->direction);
    const auto toRange = audioChannelRangeForPort (*to->descriptor, to->portId, to->direction);
    if (! fromRange.has_value() || ! toRange.has_value())
        return;

    const auto channelCount = juce::jmin (fromRange->count, toRange->count);
    if (channelCount <= 0)
        return;

    // Wide sources sum into mono ports that opt in.
    // Channel count alone would catch mono plugin inputs.
    // See portSumsWiderSources() in GraphTypes.h.
    // Currently only Oscillator FM In.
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
    // Cutting the active MidiSwitch input would stick notes.
    // Every edge teardown passes here, so check here.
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

    // Same for ScaleFit: held Key/Chord notes would stick.
    if (const auto* toDesc = getNodeDescriptor (edge.toNode);
        toDesc != nullptr && toDesc->kind == NodeKind::ScaleFit)
        if (auto* scaleFit = dynamic_cast<ScaleFitProcessor*> (getLiveProcessor (edge.toNode)))
            scaleFit->notifySideInputDisconnected (edge.toPort);

    if (const auto* toDesc = getNodeDescriptor (edge.toNode);
        toDesc != nullptr && toDesc->kind == NodeKind::Chord)
        if (auto* chordNode = dynamic_cast<ChordProcessor*> (getLiveProcessor (edge.toNode)))
            chordNode->notifySideInputDisconnected (edge.toPort);

    // Last key cable gone means self-detection again.
    // The edge is still in `edges`, so skip it.
    refreshKeyInputWired (edge.toNode, edge.id);

    // Release notes the MIDI receiver still holds.
    releaseMidiEdgeReceiver (edge);

    // Removing the tap drops both legs at once.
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
        if (traits.syncLatency (*processor, hasLatencyAutomation (id)))
            graph.rebuild();
}

bool GraphModel::hasLatencyAutomation (NodeId id) const
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return false;

    for (auto key = automationTargetKeys.lower_bound ({ id, 0 }); key != automationTargetKeys.end() && key->first == id; ++key)
        if (nodeKindParamAffectsLatency (it->second.kind, key->second))
            return true;
    return false;
}

int GraphModel::getUpstreamAudioLatencySamples (NodeId id) const
{
    if (descriptors.find (id) == descriptors.end())
        return 0;

    // DESIGN NOTE: walks live connections, not canvas edges.
    // Tunnels, Group I/O and freeze players exist only there.
    // Every source counts, as in RenderPlanBuilder's alignment.
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> sourcesOf;
    for (const auto& c : graph.getConnections())
        if (c.source.nodeID != c.destination.nodeID)
            sourcesOf[c.destination.nodeID.uid].push_back (c.source.nodeID.uid);

    const auto ownLatency = [this] (std::uint32_t uid)
    {
        const auto* node = graph.getNodeForId (juce::AudioProcessorGraph::NodeID { uid });
        const auto* proc = node != nullptr ? node->getProcessor() : nullptr;
        return proc != nullptr ? juce::jmax (0, proc->getLatencySamples()) : 0;
    };

    // Iterative post-order: deep chains would overflow recursion.
    const auto root = toGraphNodeId (id).uid;
    std::unordered_map<std::uint32_t, int> outputLatency;
    std::unordered_set<std::uint32_t> onStack { root };
    std::vector<std::pair<std::uint32_t, size_t>> stack { { root, 0 } };

    while (! stack.empty())
    {
        const auto uid = stack.back().first;
        const auto& sources = sourcesOf[uid];

        if (auto& next = stack.back().second; next < sources.size())
        {
            const auto source = sources[next++];
            if (outputLatency.count (source) == 0 && onStack.insert (source).second)
                stack.push_back ({ source, 0 });
            continue;
        }

        int inputLatency = 0;
        for (const auto source : sources)
            if (const auto it = outputLatency.find (source); it != outputLatency.end())
                inputLatency = juce::jmax (inputLatency, it->second);

        outputLatency[uid] = inputLatency + (uid == root ? 0 : ownLatency (uid));
        onStack.erase (uid);
        stack.pop_back();
    }

    return outputLatency[root];
}

} // namespace loom
