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

    // A brand new project starts with a real destination for audio already
    // on the canvas, mirroring M3's acceptance test fixture position (see
    // GraphModelTests.cpp) rather than leaving the user to dig it out of the
    // palette. loadProjectFromFile() replaces the whole graph via
    // projectState.loadInto()'s clear()+rebuild, so this only shows up for a
    // genuinely new/unsaved project. A Mixer is added and pre-wired into it
    // too, so a new project already has somewhere obvious to plug
    // instrument/effect chains into rather than routing everything straight
    // to Output by hand.
    const auto outputId = addNode (NodeKind::Output, { 800.0f, 200.0f });
    const auto mixerId = addNode (NodeKind::Mixer, { 480.0f, 200.0f });
    connectEdge (mixerId, 2, outputId, 1);

    // A freshly launched project opens stopped, not playing. See
    // TransportState's class comment for why the class-level default is
    // still true (plenty of unrelated test call sites rely on it).
    graphModel.getTransportState().stop();

    // Not itself unsaved-user-work: clear the dirty flag (and the
    // touched-node set autosaveToFile() reads) addNode()/connectEdge() above
    // just set, so a freshly-constructed project (no currentProjectFile yet,
    // nothing worth autosaving) doesn't immediately read as dirty.
    dirty = false;
    saveTouchedTracker.touchedNodeIds.clear();
}

NodeDescriptor ProjectController::buildDescriptor (NodeKind kind, NodeId id, juce::Point<float> position)
{
    NodeDescriptor d;
    d.id = id;
    d.kind = kind;
    d.canvasPosition = position;

    // Port/param ids are per-node-kind constants, unique only within one
    // node. Each kind declares its own in its <Kind>Traits.cpp; a kind with
    // no buildDescriptor hook (Group, Note, PluginInstance before a plugin
    // is picked) starts with no ports or params.
    if (const auto build = nodeKindTraits (kind).buildDescriptor)
        build (d);

    // Knob double-click-to-reset (ParamDescriptor::resetValue): each param's
    // defaultValue is still its fresh, never-mutated value here.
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
    // Recorder: any already-armed node needs a fresh take file ready
    // BEFORE transport actually starts, so the record start is genuinely
    // sample-accurate — see RecorderProcessor.h's "writer lifetime
    // hand-off" DESIGN NOTE for why this can't happen reactively once
    // playback is already under way.
    prepareArmedRecorderTakes();

    // MidiRecorder: same "prepare before playback starts" reasoning as
    // Recorder above, though there's no disk I/O to race here — see
    // MidiRecorderProcessor.h's own "arm lifecycle" DESIGN NOTE.
    prepareArmedMidiRecorderTakes();

    // Mixer record buttons: same "open before playback starts" reasoning,
    // which is also what keeps every armed channel sample-aligned.
    prepareArmedMixerTakes();

    // Automation record: Record arms, Play starts the run.
    recordLimitNoticed = false;

    graphModel.getTransportState().play();
}

bool ProjectController::stop (std::vector<NodeId>* changedNodeIds)
{
    // Any open take at all means the arrangement (and maybe a new lane)
    // changes below, whether syncRecordingJumps or the explicit close
    // writes it.
    bool changed = ! openAutomationTakes.empty() || ! openSwitchTakes.empty();

    // Automation record: close every open take at the stop position, or
    // at the song end the audio thread already stopped on. Before the
    // transport resets its position to 0.
    syncRecordingJumps();
    if (! openAutomationTakes.empty() || ! openSwitchTakes.empty())
        closeRecordingTakes (recordPositionBeats());

    // Piano Roll recording: merge what armed rolls captured, while the
    // transport still knows the stop beat that closes held notes.
    if (finalizePianoRollTakes (changedNodeIds))
        changed = true;

    // Pause/resume: where this Stop left the song, for resume() and pause().
    // A Stop while already stopped (a second press, the song-end auto-stop
    // after the audio thread already rewound) forgets it: resume plays from
    // the top then.
    auto& transport = graphModel.getTransportState();
    resumeBeats = transport.isPlaying() ? juce::jmax (0.0, transport.ppqAtSample (transport.getSamplePosition()))
                                        : -1.0;

    transport.stop();

    // Recorder: "stop... when transport stops" (RecorderProcessor.h's own
    // spec) — finalize whatever's in flight now rather than waiting for
    // processBlock()'s own edge detection to (eventually) hand its writer
    // back on its own; this makes the file's on-disk state deterministic
    // by the time stop() returns instead of racing the next audio callback.
    finalizeRecorderTakes();

    // MidiRecorder: same "finalize on stop" reasoning as Recorder above.
    if (finalizeMidiRecorderTakes (changedNodeIds))
        changed = true;

    // Mixer record buttons: same "finalize on stop" reasoning as Recorder.
    finalizeMixerTakes();

    // Resampler node design: a transport stop already forces
    // ResamplerCaptureProcessor::processBlock to finalize any capture in
    // flight immediately (see that class's own "capture start/stop state
    // machine" DESIGN NOTE) — this drains the result into a real section
    // right away instead of waiting for the next 30Hz poll.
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

    // Parks the play head where it stopped, so the ruler shows it there and
    // any Play, not only resume(), carries on from it.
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
    // stop() is idempotent on the transport itself (already stopped, already
    // at 0), so reusing it keeps the two Stop paths from drifting apart.
    //
    // DESIGN NOTE: skipped if the user already pressed Play again between
    // the audio-thread stop and this tick, so a fresh Play is never cut
    // short. The recorders' own stop edge detection still closes the old
    // takes in that case, just a block later.
    if (! isPlaying())
        (void) stop();
}

NodeId ProjectController::addNode (NodeKind kind, juce::Point<float> position, NodeId parentGroupId)
{
    const NodeId id = nextNodeId++;
    auto descriptor = buildDescriptor (kind, id, position);
    descriptor.parentGroupId = parentGroupId;

    // Tunnel: a new Tunnel In opens a fresh channel, "Tunnel 1", "Tunnel 2"
    // and so on. A new Tunnel Out joins the newest Tunnel In's channel and
    // kind, the one the user most likely just placed, so the pair works
    // with no setup.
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
    // A tunnel's state is its channel, picked fresh by addNode; a preset
    // would pin every new one to the same channel.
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
            // A corrupt/unusable "default" preset must not sink the whole
            // palette drop — fall through to a plain node instead.
        }
    }

    return addNode (kind, position, parentGroupId);
}

void ProjectController::removeNode (NodeId id)
{
    // Subgraph freeze: a frozen node, or a group holding one, stays until
    // its set is unfrozen.
    if (freezeLocksNodeOrContents (id))
        return;

    removeNodeImpl (id, true);
}

EdgeId ProjectController::dissolveNode (NodeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort)
{
    if (graphModel.getNodeDescriptor (id) == nullptr || freezeLocksNodeOrContents (id))
        return invalidEdgeId;

    // A wire ending on the node, or inside a dissolved Group, would vanish
    // with it in the same gesture.
    const auto descendants = collectGroupDescendants (id);
    const auto goesAway = [&] (NodeId n)
    { return n == id || std::find (descendants.begin(), descendants.end(), n) != descendants.end(); };
    if (goesAway (from) || goesAway (to))
        return invalidEdgeId;

    // connectEdge() opens the one undo step; the removal folds into it.
    const auto bridgeId = connectEdge (from, fromPort, to, toPort);
    if (bridgeId == invalidEdgeId)
        return invalidEdgeId;

    removeNodeImpl (id, false);
    return bridgeId;
}

void ProjectController::removeNodeImpl (NodeId id, bool openUndoStep)
{
    // A Resampler being deleted mid-capture: close its session file so the
    // WAV is finalized rather than left with an unwritten header. Harmless
    // no-op for every other node kind.
    closeResamplerSession (id);

    // Node grouping: deleting a Group deletes what is inside it — its own
    // Group Input/Output children and every ordinary member, nested groups
    // included, as one undo step. Delete means delete; promoting the
    // members one level up instead is ungroupNode()'s job alone. See this
    // method's own doc comment in ProjectController.h. Collected up front,
    // before any mutation: graphModel.removeNode() below mutates the very
    // map getAllNodes() returns a live reference into, so iterating it
    // directly while mutating would be undefined behaviour.
    const auto descendants = collectGroupDescendants (id);

    // Node grouping: drop this node's own exposed-param mirror(s) from its
    // parent Group before it disappears — otherwise the Group's box would
    // keep showing a knob that redirects to a now-deleted node. Must run
    // before graphModel.removeNode() below (setGroupParamExposed needs
    // `id` and its parent Group to both still resolve); the persistence
    // half is deferred until after projectState.removeNode() opens this
    // gesture's one undo transaction (order within a transaction doesn't
    // matter, only that no other beginNewTransaction() call happens in
    // between).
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

    // DESIGN NOTE: the tree's plugin state blob is only written at save, so
    // undoing a delete rebuilt the plugin from the last-saved patch (or its
    // defaults on a never-saved project), losing every edit since. Write the
    // live state into the tree before the removal transaction captures it;
    // setPluginState is not an undo step, so the node child the undo history
    // re-adds carries it. Same capture saveProjectToFile() does.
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

    // Must happen before graphModel.removeNode() destroys the live
    // processor — see PluginGuiManager's class comment. A no-op if no
    // editor is open for `id` (or `id` isn't a plugin node at all).
    pluginGuiManager.closeEditor (id);

    graphModel.removeNode (id);
    if (openUndoStep)
        projectState.removeNode (id);   // opens the ONE transaction for this whole operation
    else
        projectState.removeNodeNoTransaction (id);

    // A descendant needs no exposed-param cleanup of its own: its mirror
    // lives on `id` (or on a nested Group under it), and that group is
    // going away in this very gesture, so the mirror disappears with it.
    // projectState.removeNodeNoTransaction(), not removeNode(): every
    // descendant must fold into the transaction opened just above rather
    // than each opening its own. closeEditor() is a harmless no-op for a
    // non-plugin descendant — called regardless for the same defensive
    // reason as the target node above.
    for (const auto memberId : descendants)
    {
        pluginGuiManager.closeEditor (memberId);
        graphModel.removeNode (memberId);
        projectState.removeNodeNoTransaction (memberId);
    }

    persistGroupUnexposes (exposedMirrorsToRemove, false);

    // Arrangement panel: deleting a switch (or a group holding one) removes
    // its lane in this same undo step, so Undo brings both back.
    pruneArrangementAfterGraphEdit();
}

bool ProjectController::renameNode (NodeId id, juce::String name)
{
    if (graphModel.getNodeDescriptor (id) == nullptr)
        return false;

    graphModel.renameNode (id, name);

    // Reuses the same groupName tree property Group/Macro rename already
    // writes through — see NodeDescriptor::name's own comment for why one
    // shared field/property rather than a per-kind one.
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

    // projectState.connect() opens this gesture's undo transaction. The
    // amount is mirrored from GraphModel, which may start a cable at a
    // non-zero depth (a Math input, see GraphModel::connect).
    const auto* edge = graphModel.getEdge (id);
    projectState.connect (id, from, fromPort, to, toPort, edge != nullptr ? edge->amount : 0.0f);

    // Mixer's/MidiSwitch's inputs both used to self-grow here as a side
    // effect of filling the last free one — replaced by explicit "+"/"✕"
    // buttons on each node (see GraphModel::addMixerInput's and
    // addMidiSwitchInput's own doc comments for why), so connecting into
    // either's last free input no longer mints a new one as a side effect.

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

    // The original wire stays until both legs are accepted, so a refusal only
    // has to undo GraphModel. ProjectState is written after the last check,
    // which keeps a refused splice out of the undo history.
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

    // A Control cable spliced through a node keeps its depth and polarity
    // on the leg that still reaches the original target; the first leg
    // keeps whatever connect() started it at (depth 1 into a Math input).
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

std::vector<ProjectController::EdgeMeterLevel> ProjectController::pollEdgeMeters() const
{
    std::vector<EdgeMeterLevel> levels;
    levels.reserve (graphModel.getAllEdges().size());

    for (const auto& entry : graphModel.getAllEdges())
    {
        const auto edgeId = entry.first;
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
                             graphModel.getEdgeClipCount (edgeId) });
    }

    return levels;
}

ProjectController::AllNodeStateSnapshot ProjectController::pollAllNodeState()
{
    AllNodeStateSnapshot snapshot;

    // Resampler node design: drained once per tick here (in addition to
    // stop()'s own immediate drain) so a capture that finishes mid-play
    // becomes a usable, selected section within one poll interval rather
    // than only at the next transport stop.
    drainResamplerCaptures();

    // Release nodes left by removed MIDI cables, once they have fired.
    graphModel.retireFinishedMidiReleases();

    // A plugin's own editor is not a hand on Loom's knob: it never latches
    // an automation take.
    const std::function<void (NodeId, uint32_t, float)> applyPluginParamChange = [this] (NodeId nodeId, uint32_t paramId, float value)
    {
        const juce::ScopedValueSetter<bool> suspend (recordHookSuspended, true);
        setParam (nodeId, paramId, value);
    };

    for (const auto& [id, descriptor] : graphModel.getAllNodes())
    {
        // The modulation live-value scan applies regardless of NodeKind, so
        // it runs unconditionally, once per node, alongside the kind's own
        // pollState hook - not one more separate pass.
        for (const auto& param : descriptor.params)
            if (param.mappedControlPort.has_value() || graphModel.isMidiModulationTarget (id, param.id)
                || graphModel.isAutomationTarget (id, param.id))
                if (const auto live = graphModel.getModulationRouter().tryGetLiveValue (id, param.id))
                    snapshot.modulatedValueChanges.push_back ({ id, param.id, *live });

        // A frozen node is suspended and locked. Its kind poll would only
        // mirror plugin param drift through setParam, which refuses it, so
        // the same change would be reported again on every tick.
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

    // An autosave still writing its older snapshot could otherwise land
    // after this write, leaving the file stale while the UI reads saved.
    // Both write currentProjectFile. A job is one bounded file write.
    while (autosaveWritePool.getNumJobs() > 0)
        juce::Thread::sleep (1);

    if (! file.replaceWithText (projectState.toXmlString()))
        return false;

    currentProjectFile = file;
    dirty = false;
    // Every plugin node's captured state is now fully fresh, unconditionally
    // — nothing is "specially touched" relative to that anymore, so
    // autosaveToFile()'s incremental capture should start from a clean slate
    // too (see saveTouchedTracker's own declaration comment).
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
    return true;
}

void ProjectController::autosaveToFile (const juce::File& file)
{
    // Optimistic: this attempt supersedes whatever a previous attempt's
    // background job may have reported. Set back to true below, from that
    // job itself, only if THIS write fails — otherwise a transient failure
    // would leave isDirty() permanently true even after a later attempt
    // genuinely succeeds.
    autosaveWriteFailed = false;

    // Incremental: unlike saveProjectToFile() above, which unconditionally
    // calls getStateInformation() on EVERY live plugin node, this only
    // re-captures a node that could plausibly have a different result than
    // what's already sitting in the tree — see autosaveToFile()'s own
    // declaration comment in ProjectController.h for the full "why this
    // pair of conditions is exact, not an approximation" reasoning.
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

    // Building the XML string is still a synchronous whole-tree walk (a
    // ValueTree can't be incrementally patched into an existing on-disk file
    // without risking a half-written/corrupt project if the app or machine
    // dies mid-write), but it's plain in-memory string-building — the part
    // that could actually stall the message thread, which also owns the
    // native window and the WebView, was always the disk write below, not
    // this. That part now runs on autosaveWritePool's background thread
    // instead (see that member's own declaration comment for why capturing
    // `this` in the job below is safe).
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
    // A loaded project always opens stopped, even if transport was playing
    // before the load — see TransportState's own class comment.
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
    // Automation record: load drops open takes and turns Record off.
    openAutomationTakes.clear();
    openSwitchTakes.clear();
    recordArmed = false;
    rebuildArrangementFromProjectState();

    // The loaded tree's node ids come from whatever was current when it was
    // saved — nextNodeId must jump past all of them, or the next addNode()/
    // loadPlugin() in this (possibly brand new) ProjectController could
    // assign an id that collides with one just restored.
    nextNodeId = 1;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        nextNodeId = juce::jmax (nextNodeId, id + 1);

    // loadProjectFromFile sets the file after this returns.
    currentProjectFile = juce::File{};
    dirty = false;
    // A freshly loaded tree's plugin state is fully fresh by construction —
    // same "clean slate" reasoning as saveProjectToFile()'s own clear.
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
    return true;
}

void ProjectController::newProject (double defaultTempo)
{
    // Same live-processor-destruction hazard undo()/redo() already guard
    // against — projectState.resetToEmpty() below is about to tear down the
    // whole live graph (via addNode()'s own GraphModel wiring as the default
    // nodes get rebuilt), which would orphan any currently-open plugin
    // editor's window.
    pluginGuiManager.closeAllEditors();

    projectState.resetToEmpty();
    graphModel.clear();

    // Node ids restart from 1 — there is nothing left to collide with, same
    // as a genuinely fresh ProjectController's own nextNodeId initializer.
    nextNodeId = 1;

    // Mirrors the constructor's own "a brand new project starts with a real
    // destination for audio already on the canvas" default — see its own
    // comment for the full rationale. addNode()/connectEdge() both go
    // through the normal validated path, so the default graph this produces
    // is byte-identical to what a fresh ProjectController() builds.
    const auto outputId = addNode (NodeKind::Output, { 800.0f, 200.0f });
    const auto mixerId = addNode (NodeKind::Mixer, { 480.0f, 200.0f });
    connectEdge (mixerId, 2, outputId, 1);

    graphModel.getTransportState().setTempo (defaultTempo);
    // A new project always opens stopped, even if transport was playing
    // before this call — see TransportState's own class comment.
    graphModel.getTransportState().stop();
    resumeBeats = -1.0;
    projectState.setTempo (defaultTempo);

    // Arrangement panel: New Project clears the arrangement; resetToEmpty()
    // already dropped the Arrangement child.
    detachedArrangementLanes.clear();
    detachedAutomationLanes.clear();
    openAutomationTakes.clear();   // automation record: see loadProjectFromFile
    openSwitchTakes.clear();
    recordArmed = false;
    rebuildArrangementFromProjectState();

    // Not itself unsaved-user-work, and there is no file to autosave/save
    // back over either — reset every piece of "what's the current project"
    // state to the same values a fresh ProjectController() starts with.
    currentProjectFile = juce::File{};
    dirty = false;
    saveTouchedTracker.touchedNodeIds.clear();
    autosaveWriteFailed = false;
}

} // namespace loom
