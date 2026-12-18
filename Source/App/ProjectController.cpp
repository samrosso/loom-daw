#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../PluginHosting/SandboxedPluginNode.h"

namespace loom
{

ProjectController::ProjectController()
{
    sampleFormatManager.registerBasicFormats();
    projectState.getTree().addListener (&dirtyTracker);
    projectState.getTree().addListener (&saveTouchedTracker);

    // New projects start with Mixer wired into Output.
    // Loading replaces the graph anyway.
    const auto outputId = addNode (NodeKind::Output, { 800.0f, 200.0f });
    const auto mixerId = addNode (NodeKind::Mixer, { 480.0f, 200.0f });
    connectEdge (mixerId, 2, outputId, 1);

    // Open stopped. TransportState defaults to playing for tests.
    graphModel.getTransportState().stop();

    // Not user work: clear the dirty state again.
    dirty = false;
    saveTouchedTracker.touchedNodeIds.clear();
}

NodeDescriptor ProjectController::buildDescriptor (NodeKind kind, NodeId id, juce::Point<float> position)
{
    NodeDescriptor d;
    d.id = id;
    d.kind = kind;
    d.canvasPosition = position;

    // Port/param ids are per-kind, declared in <Kind>Traits.cpp.
    // Kinds without buildDescriptor start empty.
    if (const auto build = nodeKindTraits (kind).buildDescriptor)
        build (d);

    // Values are still fresh here, so capture resetValue.
    for (auto& p : d.params)
        p.resetValue = p.defaultValue;

    applyDerivedParamFlags (d);
    return d;
}

void ProjectController::setTempo (double bpm)
{
    bpm = juce::jlimit (20.0, 300.0, bpm);
    graphModel.getTransportState().setTempo (bpm);
    projectState.setTempo (bpm);
}

double ProjectController::getTempo() const
{
    return graphModel.getTransportState().getTempo();
}

void ProjectController::play()
{
    // Recorder takes must be ready before transport starts.
    // See RecorderProcessor.h's writer hand-off note.
    prepareArmedRecorderTakes();

    // Likewise for MidiRecorder, see its arm lifecycle note.
    prepareArmedMidiRecorderTakes();

    // Mixer takes too, keeping channels sample-aligned.
    prepareArmedMixerTakes();

    // Automation record: Record arms, Play starts the run.
    recordLimitNoticed = false;

    graphModel.getTransportState().play();
}

bool ProjectController::stop (std::vector<NodeId>* changedNodeIds)
{
    // Open takes mean the arrangement will change.
    bool changed = ! openAutomationTakes.empty() || ! openSwitchTakes.empty();

    // Close takes before transport resets position to 0.
    syncRecordingJumps();
    if (! openAutomationTakes.empty() || ! openSwitchTakes.empty())
        closeRecordingTakes (recordPositionBeats());

    // Merge while the transport still knows the stop beat.
    if (finalizePianoRollTakes (changedNodeIds))
        changed = true;

    // Remember where Stop left off, for resume() and pause().
    // A second Stop forgets it.
    auto& transport = graphModel.getTransportState();
    resumeBeats = transport.isPlaying() ? juce::jmax (0.0, transport.ppqAtSample (transport.getSamplePosition()))
                                        : -1.0;

    transport.stop();

    // Finalize now, so files are complete on return.
    finalizeRecorderTakes();

    // Finalize MidiRecorder takes on stop too.
    if (finalizeMidiRecorderTakes (changedNodeIds))
        changed = true;

    // Mixer takes too.
    finalizeMixerTakes();

    // Drain captures into sections now, not next poll.
    if (drainResamplerCaptures (changedNodeIds))
        changed = true;

    // Arrangement panel: Stop reattaches every lane.
    if (! detachedAutomationLanes.empty())
    {
        detachedAutomationLanes.clear();
        publishAutomationLanes();
    }
    if (! detachedArrangementLanes.empty())
    {
        detachedArrangementLanes.clear();
        publishArrangementLanes();
    }

    return changed;
}

bool ProjectController::pause (std::vector<NodeId>* changedNodeIds)
{
    const bool changed = stop (changedNodeIds);

    // Park the play head so Play carries on here.
    if (resumeBeats >= 0.0)
        graphModel.getTransportState().requestSeekBeats (resumeBeats);
    return changed;
}

void ProjectController::resume()
{
    if (! isPlaying() && resumeBeats >= 0.0)
        graphModel.getTransportState().requestSeekBeats (resumeBeats);
    play();
}

bool ProjectController::isPlaying() const
{
    return graphModel.getTransportState().isPlaying();
}

void ProjectController::handleTransportAutoStopped()
{
    // Reuse stop() so both Stop paths stay identical.
    //
    // DESIGN NOTE: skipped if Play was pressed again meanwhile.
    // Recorders' edge detection still closes old takes.
    if (! isPlaying())
        (void) stop();
}

NodeId ProjectController::addNode (NodeKind kind, juce::Point<float> position, NodeId parentGroupId)
{
    const NodeId id = nextNodeId++;
    auto descriptor = buildDescriptor (kind, id, position);
    descriptor.parentGroupId = parentGroupId;

    // New Tunnel In gets a fresh channel.
    // New Tunnel Out joins the newest In's channel and kind.
    if (kind == NodeKind::TunnelIn)
    {
        for (int n = 1;; ++n)
        {
            const juce::String candidate = "Tunnel " + juce::String (n);
            if (tunnelsOnChannel (candidate).empty())
            {
                descriptor.tunnelChannel = candidate;
                break;
            }
        }
    }
    else if (kind == NodeKind::TunnelOut)
    {
        const NodeDescriptor* newestIn = nullptr;
        for (const auto& [otherId, other] : graphModel.getAllNodes())
            if (other.kind == NodeKind::TunnelIn && other.tunnelChannel.isNotEmpty()
                && (newestIn == nullptr || otherId > newestIn->id))
                newestIn = &other;

        if (newestIn != nullptr)
        {
            descriptor.tunnelChannel = newestIn->tunnelChannel;
            if (! newestIn->ports.empty())
                descriptor.ports = { tunnelPortDescriptor (NodeKind::TunnelOut, newestIn->ports.front().kind) };
        }
    }

    graphModel.addNode (descriptor);
    projectState.addNode (descriptor);

    return id;
}

NodeId ProjectController::addNodeWithDefaultPreset (NodeKind kind, juce::Point<float> position, NodeId parentGroupId,
                                                   double sampleRate, int blockSize, juce::File presetsRoot)
{
    // No tunnel presets: they would pin one channel.
    const bool eligible = kind != NodeKind::Group && kind != NodeKind::GroupInput
                       && kind != NodeKind::GroupOutput && kind != NodeKind::PluginInstance
                       && ! nodeKindIsTunnel (kind);

    if (eligible)
    {
        const auto file = defaultPresetFile (presetGroupFolder (presetsRoot, kind, {}));
        if (file.existsAsFile())
        {
            const auto id = createNodeFromPreset (file, position, parentGroupId, sampleRate, blockSize);
            if (id != invalidNodeId)
                return id;
            // A corrupt default preset falls through to plain.
        }
    }

    return addNode (kind, position, parentGroupId);
}

void ProjectController::removeNode (NodeId id)
{
    // Frozen nodes stay until unfrozen.
    if (freezeLocksNodeOrContents (id))
        return;

    removeNodeImpl (id, true);
}

void ProjectController::removeNodes (const std::vector<NodeId>& ids)
{
    beginUndoGroup();
    for (const auto id : ids)
        removeNode (id);
    endUndoGroup();
}

EdgeId ProjectController::dissolveNode (NodeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort)
{
    if (graphModel.getNodeDescriptor (id) == nullptr || freezeLocksNodeOrContents (id))
        return invalidEdgeId;

    // Its wires, including inside Groups, would vanish too.
    const auto descendants = collectGroupDescendants (id);
    const auto goesAway = [&] (NodeId n)
    { return n == id || std::find (descendants.begin(), descendants.end(), n) != descendants.end(); };
    if (goesAway (from) || goesAway (to))
        return invalidEdgeId;

    // connectEdge() opens the undo step; removal joins it.
    const auto bridgeId = connectEdge (from, fromPort, to, toPort);
    if (bridgeId == invalidEdgeId)
        return invalidEdgeId;

    removeNodeImpl (id, false);
    return bridgeId;
}

void ProjectController::removeNodeImpl (NodeId id, bool openUndoStep)
{
    // Finalize a mid-capture WAV header. No-op otherwise.
    closeResamplerSession (id);

    // Deleting a Group deletes its contents, one undo step.
    // Collect first: removeNode() mutates the live node map.
    const auto descendants = collectGroupDescendants (id);

    // Drop this node's mirrors on its parent Group.
    // Must precede removeNode(), while ids still resolve.
    // Persist later, inside this gesture's one transaction.
    std::vector<GroupUnexpose> exposedMirrorsToRemove;
    if (const auto* desc = graphModel.getNodeDescriptor (id))
    {
        std::vector<uint32_t> exposedParamIds;
        for (const auto& param : desc->params)
            if (param.exposedToGroup)
                exposedParamIds.push_back (param.id);

        // Cascades outward too, see unexposeGroupParamChain.
        for (const auto paramId : exposedParamIds)
            for (auto& removal : unexposeGroupParamChain (id, paramId))
                exposedMirrorsToRemove.push_back (std::move (removal));
    }

    // DESIGN NOTE: plugin state is only written at save.
    // Capture it now so undo restores live edits.
    const auto captureLivePluginState = [this] (NodeId nodeId)
    {
        const auto* nodeDesc = graphModel.getNodeDescriptor (nodeId);
        if (nodeDesc == nullptr || nodeDesc->kind != NodeKind::PluginInstance)
            return;

        if (auto* processor = graphModel.getLiveProcessor (nodeId))
        {
            juce::MemoryBlock state;
            processor->getStateInformation (state);
            projectState.setPluginState (nodeId, state);
        }
    };
    captureLivePluginState (id);
    for (const auto memberId : descendants)
        captureLivePluginState (memberId);

    // Close editor before the processor is destroyed.
    pluginGuiManager.closeEditor (id);

    graphModel.removeNode (id);
    if (openUndoStep)
        projectState.removeNode (id);   // opens the ONE transaction for this operation.
    else
        projectState.removeNodeNoTransaction (id);

    // Descendants' mirrors vanish with their groups.
    // NoTransaction folds each into the open undo step.
    for (const auto memberId : descendants)
    {
        pluginGuiManager.closeEditor (memberId);
        graphModel.removeNode (memberId);
        projectState.removeNodeNoTransaction (memberId);
    }

    persistGroupUnexposes (exposedMirrorsToRemove, false);

    // Switch lanes go in the same undo step.
    pruneArrangementAfterGraphEdit();
}

bool ProjectController::renameNode (NodeId id, juce::String name)
{
    if (graphModel.getNodeDescriptor (id) == nullptr)
        return false;

    graphModel.renameNode (id, name);

    // Same groupName property Group rename writes.
    projectState.setGroupName (id, std::move (name));
    return true;
}

bool ProjectController::setNodeColor (NodeId id, juce::String color)
{
    if (graphModel.getNodeDescriptor (id) == nullptr)
        return false;

    graphModel.setNodeColor (id, color);
    projectState.setNodeColor (id, std::move (color));
    return true;
}

EdgeId ProjectController::connectEdge (NodeId from, PortId fromPort, NodeId to, PortId toPort)
{
    if (freezeLocksEdge (from, to))
        return invalidEdgeId;

    const auto id = graphModel.connect (from, fromPort, to, toPort);
    if (id == invalidEdgeId)
        return id;

    // connect() may start at non-zero depth; mirror it.
    const auto* edge = graphModel.getEdge (id);
    projectState.connect (id, from, fromPort, to, toPort, edge != nullptr ? edge->amount : 0.0f);

    return id;
}

bool ProjectController::disconnectEdge (EdgeId id)
{
    if (graphModel.getEdge (id) == nullptr || edgeLockedByFreeze (id))
        return false;

    graphModel.disconnect (id);
    projectState.disconnect (id);
    return true;
}

std::optional<std::pair<EdgeId, EdgeId>> ProjectController::spliceNodeOntoEdge (NodeId nodeId, EdgeId edgeId,
                                                                                PortId inPort, PortId outPort,
                                                                                const std::vector<NodeMove>& moves,
                                                                                bool joinNodeAdd)
{
    if (joinNodeAdd)
        projectState.beginUndoStepOrJoinNodeAdd (nodeId);
    else
        projectState.beginUndoStep();

    applyNodeMoves (moves);

    const auto* edge = graphModel.getEdge (edgeId);
    if (edge == nullptr || edge->fromNode == nodeId || edge->toNode == nodeId)
        return std::nullopt;

    if (isNodeFrozen (nodeId) || freezeLocksEdge (edge->fromNode, edge->toNode))
        return std::nullopt;

    // Copied: connect() below inserts into the map `edge` points into.
    const auto original = *edge;

    const auto findExisting = [this] (NodeId from, PortId fromPort, NodeId to, PortId toPort)
    {
        for (const auto& [id, e] : graphModel.getAllEdges())
            if (e.fromNode == from && e.fromPort == fromPort && e.toNode == to && e.toPort == toPort)
                return id;
        return invalidEdgeId;
    };

    // Keep the original until both legs are accepted.
    // ProjectState is written last, keeping refusals out of undo.
    const auto existingFirst = findExisting (original.fromNode, original.fromPort, nodeId, inPort);
    const auto firstId = existingFirst != invalidEdgeId
                             ? existingFirst
                             : graphModel.connect (original.fromNode, original.fromPort, nodeId, inPort);
    if (firstId == invalidEdgeId)
        return std::nullopt;

    const auto existingSecond = findExisting (nodeId, outPort, original.toNode, original.toPort);
    const auto secondId = existingSecond != invalidEdgeId
                              ? existingSecond
                              : graphModel.connect (nodeId, outPort, original.toNode, original.toPort);
    if (secondId == invalidEdgeId)
    {
        if (existingFirst == invalidEdgeId)
            graphModel.disconnect (firstId);
        return std::nullopt;
    }

    graphModel.disconnect (edgeId);

    // Keep depth and polarity on the leg reaching the target.
    if (existingSecond == invalidEdgeId && (original.amount != 0.0f || original.unipolar))
    {
        graphModel.setEdgeAmount (secondId, original.amount);
        graphModel.setEdgeUnipolar (secondId, original.unipolar);
    }

    const auto mirror = [this] (EdgeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort)
    {
        const auto* e = graphModel.getEdge (id);
        projectState.connectNoTransaction (id, from, fromPort, to, toPort,
                                           e != nullptr ? e->amount : 0.0f, e != nullptr && e->unipolar);
    };

    if (existingFirst == invalidEdgeId)
        mirror (firstId, original.fromNode, original.fromPort, nodeId, inPort);
    if (existingSecond == invalidEdgeId)
        mirror (secondId, nodeId, outPort, original.toNode, original.toPort);
    projectState.disconnectNoTransaction (edgeId);

    return std::make_pair (firstId, secondId);
}

void ProjectController::moveNode (NodeId id, juce::Point<float> position)
{
    graphModel.setNodePosition (id, position);
    projectState.setNodePosition (id, position);
}

void ProjectController::moveNodes (const std::vector<NodeMove>& moves)
{
    projectState.beginUndoStep();
    applyNodeMoves (moves);
}

void ProjectController::applyNodeMoves (const std::vector<NodeMove>& moves)
{
    for (const auto& move : moves)
    {
        graphModel.setNodePosition (move.id, move.position);
        projectState.setNodePositionNoTransaction (move.id, move.position);
    }
}

// --- Arrangement panel ------------------------------------------------------

void ProjectController::setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PluginInstance)
        return;

    graphModel.setNodeAudioThreadOnly (id, audioThreadOnly);
    projectState.setNodeAudioThreadOnly (id, audioThreadOnly);
}

void ProjectController::setNodeInOverview (NodeId id, bool inOverview)
{
    graphModel.setNodeInOverview (id, inOverview);
    projectState.setNodeInOverview (id, inOverview);
}

void ProjectController::setOverviewNodePosition (NodeId id, juce::Point<float> position)
{
    graphModel.setOverviewNodePosition (id, position);
    projectState.setOverviewNodePosition (id, position);
}

void ProjectController::setOverviewNodePositions (const std::vector<NodeMove>& moves)
{
    projectState.beginUndoStep();

    for (const auto& move : moves)
    {
        graphModel.setOverviewNodePosition (move.id, move.position);
        projectState.setOverviewNodePositionNoTransaction (move.id, move.position);
    }
}

std::vector<ProjectController::EdgeMeterLevel> ProjectController::pollEdgeMeters (const std::function<bool (EdgeId)>& wanted) const
{
    std::vector<EdgeMeterLevel> levels;
    levels.reserve (graphModel.getAllEdges().size());

    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
    {
        if (wanted && ! wanted (edgeId))
            continue;

        auto kind = PortKind::Audio;
        bool touchesOutput = false;
        if (const auto* from = graphModel.getNodeDescriptor (edge.fromNode))
        {
            touchesOutput = from->kind == NodeKind::Output;
            for (const auto& port : from->ports)
                if (port.id == edge.fromPort && port.direction == PortDirection::Out)
                    kind = port.kind;
        }
        if (const auto* to = graphModel.getNodeDescriptor (edge.toNode))
            touchesOutput = touchesOutput || to->kind == NodeKind::Output;

        levels.push_back ({ edgeId,
                             graphModel.getEdgeLevel (edgeId),
                             graphModel.getEdgeRmsLevel (edgeId),
                             graphModel.getEdgeRmsLeft (edgeId),
                             graphModel.getEdgeRmsRight (edgeId),
                             graphModel.getEdgeMidiNote (edgeId),
                             graphModel.getEdgeControlValue (edgeId),
                             graphModel.getEdgeDominantTone (edgeId),
                             graphModel.getEdgePeakLeft (edgeId),
                             graphModel.getEdgePeakRight (edgeId),
                             graphModel.getEdgeTruePeakLeft (edgeId),
                             graphModel.getEdgeTruePeakRight (edgeId),
                             graphModel.getEdgeClipCount (edgeId),
                             kind,
                             kind == PortKind::Audio && touchesOutput });
    }

    return levels;
}

void ProjectController::appendModulatedValues (NodeId id, const NodeDescriptor& descriptor,
                                               std::vector<ModulatedValueChange>& out) const
{
    // Modulation live values apply to every kind.
    const bool routed = graphModel.hasRouteTarget (id);
    for (const auto& param : descriptor.params)
        if (param.mappedControlPort.has_value()
            || (routed && (graphModel.isMidiModulationTarget (id, param.id)
                           || graphModel.isAutomationTarget (id, param.id))))
            if (const auto live = graphModel.getModulationRouter().tryGetLiveValue (id, param.id))
                out.push_back ({ id, param.id, *live });
}

std::vector<ProjectController::ModulatedValueChange> ProjectController::pollModulatedValues() const
{
    std::vector<ModulatedValueChange> out;
    for (const auto& [id, descriptor] : graphModel.getAllNodes())
        appendModulatedValues (id, descriptor, out);
    return out;
}

ProjectController::AllNodeStateSnapshot ProjectController::pollAllNodeState()
{
    AllNodeStateSnapshot snapshot;

    // Drain per tick so mid-play captures appear quickly.
    drainResamplerCaptures();

    // Release nodes of removed MIDI cables, once fired.
    graphModel.retireFinishedMidiReleases();

    // Plugin editor moves never latch automation takes.
    const std::function<void (NodeId, uint32_t, float)> applyPluginParamChange = [this] (NodeId nodeId, uint32_t paramId, float value)
    {
        const juce::ScopedValueSetter<bool> suspend (recordHookSuspended, true);
        setParam (nodeId, paramId, value);
    };

    for (const auto& [id, descriptor] : graphModel.getAllNodes())
    {
        appendModulatedValues (id, descriptor, snapshot.modulatedValueChanges);

        // Frozen: setParam refuses, so drift would repeat forever.
        if (descriptor.isFrozen())
            continue;

        if (const auto poll = nodeKindTraits (descriptor.kind).pollState)
            poll ({ graphModel, id, descriptor, snapshot, applyPluginParamChange });
    }

    return snapshot;
}

juce::String ProjectController::dumpProjectXml() const
{
    return projectState.toXmlString();
}

bool ProjectController::saveProjectToFile (const juce::File& file)
{
    collectPluginStateChanges();

    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::PluginInstance)
            continue;

        auto* processor = graphModel.getLiveProcessor (id);
        if (processor == nullptr)
            continue;

        juce::MemoryBlock state;
        processor->getStateInformation (state);
        projectState.setPluginState (id, state);
    }

    // Wait, so an older autosave can't overwrite this.
    while (autosaveWritePool.getNumJobs() > 0)
        juce::Thread::sleep (1);

    if (! file.replaceWithText (projectState.toXmlString()))
        return false;

    currentProjectFile = file;
    dirty = false;
    // All plugin state is fresh; reset touched tracking.
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
    return true;
}

void ProjectController::autosaveToFile (const juce::File& file)
{
    // Reset; only a failure of THIS write sets it.
    autosaveWriteFailed = false;
    collectPluginStateChanges();

    // Incremental capture, unlike saveProjectToFile().
    // See autosaveToFile() in ProjectController.h.
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::PluginInstance)
            continue;

        const bool mightHaveChanged = saveTouchedTracker.touchedNodeIds.count (id) > 0
                                      || pluginGuiManager.isEditorOpen (id);
        if (! mightHaveChanged)
            continue;

        auto* processor = graphModel.getLiveProcessor (id);
        if (processor == nullptr)
            continue;

        juce::MemoryBlock state;
        processor->getStateInformation (state);
        projectState.setPluginState (id, state);
    }
    saveTouchedTracker.touchedNodeIds.clear();

    // XML building is in-memory and cheap enough here.
    // The disk write runs on autosaveWritePool.
    auto xml = projectState.toXmlString();

    autosaveWritePool.addJob ([this, file, xml = std::move (xml)]
    {
        if (! file.replaceWithText (xml))
        {
            juce::Logger::writeToLog ("ProjectController::autosaveToFile: failed to write " + file.getFullPathName());
            autosaveWriteFailed = true;
        }
    });

    currentProjectFile = file;
    dirty = false;
}

bool ProjectController::loadProjectFromFile (const juce::File& file, double sampleRate, int blockSize)
{
    if (! file.existsAsFile())
        return false;

    if (! loadUntitledProjectFromXml (file.loadFileAsString(), sampleRate, blockSize))
        return false;

    currentProjectFile = file;
    return true;
}

bool ProjectController::loadUntitledProjectFromXml (const juce::String& xml, double sampleRate, int blockSize)
{
    if (! projectState.fromXmlString (xml))
        return false;

    pluginGuiManager.closeAllEditors();
    projectState.loadInto (graphModel);
    graphModel.getTransportState().setTempo (projectState.getTempo());
    // Loaded projects always open stopped.
    graphModel.getTransportState().stop();
    resumeBeats = -1.0;
    reloadLivePluginNodes (sampleRate, blockSize);
    reloadLiveSamplerNodes();
    reloadLiveDrumKitNodes();
    reloadLiveAudioLoopNodes();
    reloadLivePianoInputNodes();
    reloadLiveMidiOutputNodes();
    reloadLiveResamplerNodes();
    reloadLiveFreezes();
    detachedArrangementLanes.clear();
    detachedAutomationLanes.clear();
    // Loading drops open takes and turns Record off.
    openAutomationTakes.clear();
    openSwitchTakes.clear();
    recordArmed = false;
    rebuildArrangementFromProjectState();

    // nextNodeId must jump past every loaded id.
    nextNodeId = 1;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        nextNodeId = juce::jmax (nextNodeId, id + 1);
    // Deleted nodes keep MIDI mappings; never reuse their ids.
    for (const auto& mapping : projectState.getMidiMappings())
        nextNodeId = juce::jmax (nextNodeId, mapping.targetNodeId + 1);

    // loadProjectFromFile sets the file after this returns.
    currentProjectFile = juce::File{};
    dirty = false;
    pluginStateWatcher.drain ([] (const juce::AudioProcessor*) {});
    // Freshly loaded plugin state is fully fresh.
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
    return true;
}

void ProjectController::newProject (double defaultTempo)
{
    // resetToEmpty() tears down the graph; close editors first.
    pluginGuiManager.closeAllEditors();

    projectState.resetToEmpty();
    graphModel.clear();

    // Ids restart from 1.
    nextNodeId = 1;

    // Same default graph as the constructor.
    const auto outputId = addNode (NodeKind::Output, { 800.0f, 200.0f });
    const auto mixerId = addNode (NodeKind::Mixer, { 480.0f, 200.0f });
    connectEdge (mixerId, 2, outputId, 1);

    graphModel.getTransportState().setTempo (defaultTempo);
    // New projects open stopped.
    graphModel.getTransportState().stop();
    resumeBeats = -1.0;
    projectState.setTempo (defaultTempo);

    // resetToEmpty() already dropped the Arrangement child.
    detachedArrangementLanes.clear();
    detachedAutomationLanes.clear();
    openAutomationTakes.clear();   // see loadProjectFromFile.
    openSwitchTakes.clear();
    recordArmed = false;
    rebuildArrangementFromProjectState();

    // Not user work: reset current-project state.
    currentProjectFile = juce::File{};
    dirty = false;
    pluginStateWatcher.drain ([] (const juce::AudioProcessor*) {});
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
}

} // namespace loom
