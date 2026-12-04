// Undo/redo: the full-rebuild path, the per-node delta fast path and
// the partial rebuild in between.

#include "ProjectController.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace loom
{

namespace
{
    // undo()/redo()'s pre-resync capture: every live plugin's CURRENT
    // internal state, keyed by node id, taken the same way duplicateNode()
    // captures a source plugin's state — NodeDescriptor::pluginState is
    // normally stale/empty on a live node (see duplicateNode()'s own
    // comment), so this is the only way to know what a plugin's state
    // actually was right before the undo/redo tears the live graph down.
    std::unordered_map<NodeId, juce::MemoryBlock> capturePluginStates (const GraphModel& graphModel,
                                                                       const std::unordered_set<NodeId>& skipIds)
    {
        std::unordered_map<NodeId, juce::MemoryBlock> states;
        for (const auto& [id, desc] : graphModel.getAllNodes())
        {
            if (desc.kind != NodeKind::PluginInstance || skipIds.count (id) != 0)
                continue;

            if (auto* live = graphModel.getLiveProcessor (id))
            {
                juce::MemoryBlock state;
                live->getStateInformation (state);
                states[id] = std::move (state);
            }
        }
        return states;
    }

    // True when a live plugin node can keep its running instance across an
    // undo/redo rebuild: the tree still describes the same plugin, loaded
    // the same way, with the same bus layout and ports. Anything else
    // (a different plugin under the id, a sandbox toggle, a sidechain bus
    // switched) needs a fresh instance, exactly as before.
    bool canKeepLivePlugin (const NodeDescriptor& live, const NodeDescriptor& tree)
    {
        if (tree.kind != NodeKind::PluginInstance
            || tree.pluginIdentifier != live.pluginIdentifier
            || tree.sandboxed != live.sandboxed
            || tree.pluginInputBuses.size() != live.pluginInputBuses.size()
            || tree.ports.size() != live.ports.size())
            return false;

        for (size_t i = 0; i < tree.pluginInputBuses.size(); ++i)
            if (tree.pluginInputBuses[i].busIndex != live.pluginInputBuses[i].busIndex
                || tree.pluginInputBuses[i].enabled != live.pluginInputBuses[i].enabled)
                return false;

        for (size_t i = 0; i < tree.ports.size(); ++i)
        {
            const auto& a = tree.ports[i];
            const auto& b = live.ports[i];
            if (a.id != b.id || a.kind != b.kind || a.direction != b.direction || a.channels != b.channels)
                return false;
        }

        return true;
    }
}

void ProjectController::undo (double sampleRate, int blockSize)
{
    dropRecordingTakes();   // automation record: undo during a run drops open takes
    undoOrRedo (true, sampleRate, blockSize);
    rebuildArrangementFromProjectState();
}

void ProjectController::redo (double sampleRate, int blockSize)
{
    dropRecordingTakes();
    undoOrRedo (false, sampleRate, blockSize);
    rebuildArrangementFromProjectState();
}

void ProjectController::undoOrRedo (bool isUndo, double sampleRate, int blockSize)
{
    // TouchedNodeTracker attached ONLY around this one projectState.undo()/
    // redo() call - juce::UndoManager replays exactly the property/child
    // changes this step reverts, synchronously, so the tracker's
    // touchedNodeIds set is precisely "which node(s) this step touched" by
    // the time it returns. See reloadLivePluginNodes()'s own comment for why
    // this is the signal it needs (a pluginState byte comparison, tried
    // first, was unreliable). This only mutates the tree, never a live
    // processor, so capturing plugin states AFTER it is still valid.
    TouchedNodeTracker touchedTracker (true);
    projectState.getTree().addListener (&touchedTracker);
    if (isUndo)
        projectState.undo();
    else
        projectState.redo();
    projectState.getTree().removeListener (&touchedTracker);

    lastUndoOutcome = {};
    lastUndoOutcome.touchedNodeIds.assign (touchedTracker.touchedNodeIds.begin(), touchedTracker.touchedNodeIds.end());
    for (const auto* ids : { &touchedTracker.addedEdgeIds, &touchedTracker.removedEdgeIds })
        lastUndoOutcome.touchedEdgeIds.insert (lastUndoOutcome.touchedEdgeIds.end(), ids->begin(), ids->end());
    lastUndoOutcome.touchedEdgeIds.insert (lastUndoOutcome.touchedEdgeIds.end(), touchedTracker.changedEdgeIds.begin(),
                                           touchedTracker.changedEdgeIds.end());

    // Arrangement panel fast path: a step that only replaced the Arrangement
    // child touches no node at all. undo()/redo() rebuild the arrangement
    // after this returns, whichever path ran.
    if (touchedTracker.onlyArrangement && touchedTracker.sawArrangement)
        return;

    const auto restoreMovedNodePositions = [this, &touchedTracker]
    {
        for (const auto nodeId : touchedTracker.movedNodeIds)
            for (const auto& node : projectState.getTree())
                if (node.getType() == juce::Identifier ("Node")
                    && static_cast<NodeId> (static_cast<int64_t> (node.getProperty ("id"))) == nodeId)
                {
                    graphModel.setNodePosition (nodeId, { static_cast<float> (static_cast<double> (node.getProperty ("x", 0.0))),
                                                          static_cast<float> (static_cast<double> (node.getProperty ("y", 0.0))) });
                    break;
                }
    };

    // Fast path: a step that only changed continuous param values and/or
    // canvas positions needs no graph rebuild. Without this, undoing one
    // knob move tore down and re-instantiated every plugin (seconds of
    // blocked message thread and near-silent audio during playback).
    // Topology steps try the delta path after this; anything else (tempo,
    // stepped params, Recorder/Resampler side effects outside setParam)
    // takes the full rebuild below.
    if (touchedTracker.onlyParamValuesAndPositions)
    {
        bool eligible = true;
        for (const auto& [nodeId, paramId] : touchedTracker.changedParams)
        {
            const auto* desc = graphModel.getNodeDescriptor (nodeId);
            if (desc == nullptr || desc->kind == NodeKind::Recorder || desc->kind == NodeKind::Resampler)
            {
                eligible = false;
                break;
            }

            const auto paramIt = std::find_if (desc->params.begin(), desc->params.end(),
                                               [paramId] (const ParamDescriptor& p) { return p.id == paramId; });
            if (paramIt == desc->params.end() || paramIt->stepped)
            {
                eligible = false;
                break;
            }
        }

        for (const auto nodeId : touchedTracker.movedNodeIds)
            if (graphModel.getNodeDescriptor (nodeId) == nullptr)
                eligible = false;

        if (eligible)
        {
            for (const auto& [nodeId, paramId] : touchedTracker.changedParams)
            {
                // Read the restored value back out of the tree.
                for (const auto& node : projectState.getTree())
                {
                    if (node.getType() != juce::Identifier ("Node")
                        || static_cast<NodeId> (static_cast<int64_t> (node.getProperty ("id"))) != nodeId)
                        continue;

                    for (const auto& param : node)
                        if (param.getType() == juce::Identifier ("Param")
                            && static_cast<uint32_t> (static_cast<int> (param.getProperty ("paramId"))) == paramId)
                        {
                            graphModel.setParam (nodeId, paramId,
                                                 static_cast<float> (static_cast<double> (param.getProperty ("paramDefault", 0.0))));
                            break;
                        }

                    break;
                }
            }

            restoreMovedNodePositions();
            return;
        }
    }

    // Second fast path: a step that only added/removed whole top-level nodes
    // and edges (wire, node add/remove), plus any canvas moves that rode along
    // (a node dropped on a wire), is applied as a delta. The full
    // rebuild below re-instantiated every plugin just to undo one wire
    // (3-4 s of blocked message thread and near-silent audio). Kinds with
    // live side state (plugins, samplers, loops, recorders, groups, ...)
    // keep the full path. Eligibility is decided before any graph mutation.
    if (touchedTracker.onlyTopLevelNodesAndEdges
        && (! touchedTracker.addedNodeIds.empty() || ! touchedTracker.removedNodeIds.empty()
            || ! touchedTracker.addedEdgeIds.empty() || ! touchedTracker.removedEdgeIds.empty()))
    {
        // A catalogue drop's step adds a node and replaces it (joinNodeAdd),
        // so undoing it sees the id both added and removed. With the id gone
        // from the tree that is a plain removal, which the delta path can
        // apply without reloading every plugin. Still in the tree, as after
        // a redo or a lone replaceNode, the checks below take the full path.
        auto& addedNodeIds = touchedTracker.addedNodeIds;
        auto& removedNodeIds = touchedTracker.removedNodeIds;
        std::sort (removedNodeIds.begin(), removedNodeIds.end());
        removedNodeIds.erase (std::unique (removedNodeIds.begin(), removedNodeIds.end()), removedNodeIds.end());
        addedNodeIds.erase (std::remove_if (addedNodeIds.begin(), addedNodeIds.end(),
                                            [this, &removedNodeIds] (NodeId id)
                                            {
                                                return std::binary_search (removedNodeIds.begin(), removedNodeIds.end(), id)
                                                       && ! projectState.getNodeDescriptorFromTree (id).has_value();
                                            }),
                            addedNodeIds.end());

        bool eligible = true;
        std::vector<NodeDescriptor> nodesToAdd;

        for (const auto nodeId : touchedTracker.addedNodeIds)
        {
            if (std::find (touchedTracker.removedNodeIds.begin(), touchedTracker.removedNodeIds.end(), nodeId)
                != touchedTracker.removedNodeIds.end())
            {
                eligible = false; // ProjectState::replaceNode removes and re-adds the same id
                break;
            }

            auto desc = projectState.getNodeDescriptorFromTree (nodeId);
            if (! desc.has_value())
            {
                eligible = false;
                break;
            }

            if (! nodeKindTraits (desc->kind).incrementalUndoAdd)
                eligible = false;

            if (! eligible)
                break;

            nodesToAdd.push_back (std::move (*desc));
        }

        if (eligible)
        {
            for (const auto nodeId : touchedTracker.removedNodeIds)
            {
                const auto* desc = graphModel.getNodeDescriptor (nodeId);
                if (desc == nullptr)
                {
                    eligible = false;
                    break;
                }

                if (! nodeKindTraits (desc->kind).incrementalUndoRemove)
                    eligible = false;

                if (! eligible)
                    break;
            }
        }

        if (eligible)
        {
            for (const auto edgeId : touchedTracker.removedEdgeIds)
                graphModel.disconnect (edgeId);

            for (const auto nodeId : touchedTracker.removedNodeIds)
            {
                pluginGuiManager.closeEditor (nodeId);
                graphModel.removeNode (nodeId);
            }

            for (auto& desc : nodesToAdd)
                graphModel.addNode (std::move (desc));

            bool allEdgesRestored = true;
            for (const auto edgeId : touchedTracker.addedEdgeIds)
                if (! projectState.restoreEdgeInto (graphModel, edgeId))
                    allEdgesRestored = false;

            // The tree is the source of truth; if the model rejected an
            // edge, the full path below clears the graph and rebuilds it.
            if (allEdgesRestored)
            {
                restoreMovedNodePositions();
                return;
            }
        }
    }

    // Third fast path: a step that changed only the inside of existing nodes,
    // edge amounts or the tempo is applied node by node, see
    // tryApplyNodeUndoDelta(). It mutates nothing when it returns false. A
    // root Node add or remove only qualifies as one half of a replacement:
    // the same ids both removed and added.
    const auto sameNodeIds = [] (std::vector<NodeId> a, std::vector<NodeId> b)
    {
        std::sort (a.begin(), a.end());
        a.erase (std::unique (a.begin(), a.end()), a.end());
        std::sort (b.begin(), b.end());
        b.erase (std::unique (b.begin(), b.end()), b.end());
        return a == b;
    };

    if (touchedTracker.onlyNodeInternalsAndEdgeProps
        && sameNodeIds (touchedTracker.addedNodeIds, touchedTracker.removedNodeIds)
        && tryApplyNodeUndoDelta (touchedTracker))
        return;

    // Fourth path, for everything else: node by node, so untouched nodes
    // keep their processors. See tryApplyPartialRebuild().
    if (tryApplyPartialRebuild (sampleRate, blockSize, touchedTracker))
        return;

    juce::Logger::writeToLog ("ProjectController::undoOrRedo: the partial rebuild could not restore every edge, "
                              "rebuilding the whole graph");
    lastUndoOutcome.fullRebuild = true;

    // Full rebuild. Every plugin node the tree still describes the same way
    // keeps its running instance: GraphModel::clear() leaves it in the
    // graph, loadInto() re-records its descriptor and rewires its edges.
    // Re-instantiating every plugin on every undo cost seconds per step and
    // broke plugins that do not survive a teardown/reload cycle. A crashed
    // sandbox is not kept, so undo still revives it as it always has.
    std::unordered_set<NodeId> keptPluginIds;
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::PluginInstance || graphModel.getLiveProcessor (id) == nullptr)
            continue;
        if (desc.sandboxed && hasPluginCrashed (id))
            continue;

        const auto treeDesc = projectState.getNodeDescriptorFromTree (id);
        if (treeDesc.has_value() && canKeepLivePlugin (desc, *treeDesc))
            keptPluginIds.insert (id);
    }

    // Any plugin NOT kept loses its live processor below, so its open
    // editor would dangle; close just those. A kept plugin's editor stays
    // open on the same instance.
    const auto statesBeforeResync = capturePluginStates (graphModel, keptPluginIds);
    std::unordered_map<NodeId, std::vector<ParamDescriptor>> keptParamsBefore;
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::PluginInstance)
            continue;
        if (keptPluginIds.count (id) == 0)
            pluginGuiManager.closeEditor (id);
        else
            keptParamsBefore[id] = desc.params;
    }

    projectState.loadInto (graphModel, keptPluginIds);
    graphModel.getTransportState().setTempo (projectState.getTempo());

    // A kept plugin still holds its pre-undo param values. Push only the
    // ones the restored tree disagrees with; the rest are already right,
    // and rewriting them could clobber state the plugin derives from them.
    // pluginState is never written inside an undo step (only at save, with
    // no UndoManager), so params are the only live state a step can change
    // on a plugin that kept its shape.
    for (const auto& [nodeId, before] : keptParamsBefore)
    {
        const auto* desc = graphModel.getNodeDescriptor (nodeId);
        if (desc == nullptr)
            continue;

        for (const auto& param : desc->params)
        {
            const auto old = std::find_if (before.begin(), before.end(),
                                           [&param] (const ParamDescriptor& p) { return p.id == param.id; });
            if (old == before.end() || old->defaultValue != param.defaultValue)
                graphModel.setParam (nodeId, param.id, param.defaultValue);
        }
    }

    reloadLivePluginNodes (sampleRate, blockSize, statesBeforeResync, touchedTracker.touchedNodeIds);
    reloadLiveSamplerNodes();
    reloadLiveDrumKitNodes();
    reloadLiveAudioLoopNodes();
    reloadLivePianoInputNodes();
    reloadLiveMidiOutputNodes();
    reloadLiveResamplerNodes();
    reloadLiveFreezes();
    // A rebuilt PianoRoll starts out of arrangement mode.
    publishNodeArrangementModes();
}

namespace
{
    // Every field tryApplyNodeUndoDelta() can apply, copied from `target`.
    // Whatever still differs from `target` after this is what it cannot.
    void copyNodeUndoDeltaFields (NodeDescriptor& predicted, const NodeDescriptor& target, bool structural)
    {
        // The partial rebuild also moves a node between Groups and freezes or
        // unfreezes it in place: neither touches its processor.
        if (structural)
        {
            predicted.parentGroupId = target.parentGroupId;
            predicted.frozenBy = target.frozenBy;
            predicted.freezeFile = target.freezeFile;
            predicted.freezeStartBeats = target.freezeStartBeats;
            predicted.freezeLengthBeats = target.freezeLengthBeats;
            predicted.freezeStartBar = target.freezeStartBar;
            predicted.freezeBars = target.freezeBars;
        }

        predicted.name = target.name;
        predicted.nodeColor = target.nodeColor;
        predicted.editorView = target.editorView;
        predicted.canvasPosition = target.canvasPosition;
        predicted.inOverview = target.inOverview;
        predicted.overviewPosition = target.overviewPosition;
        predicted.noteText = target.noteText;
        predicted.noteFontSize = target.noteFontSize;
        predicted.noteColor = target.noteColor;
        predicted.noteWidth = target.noteWidth;
        predicted.noteHeight = target.noteHeight;
        predicted.meterWidth = target.meterWidth;
        predicted.meterHeight = target.meterHeight;
        predicted.pianoRollWidth = target.pianoRollWidth;
        predicted.pianoRollHeight = target.pianoRollHeight;
        predicted.pianoRollScrollX = target.pianoRollScrollX;
        predicted.pianoRollScrollY = target.pianoRollScrollY;
        predicted.audioThreadOnly = target.audioThreadOnly;
        predicted.midiNotes = target.midiNotes;
        predicted.patternLengthBeats = target.patternLengthBeats;
        predicted.curvePoints = target.curvePoints;
        predicted.oscillatorWaveform = target.oscillatorWaveform;
        predicted.samplePath = target.samplePath;
        predicted.sampleFileName = target.sampleFileName;
        predicted.audioLoopTracks = target.audioLoopTracks;
        predicted.audioLoopLengthBeats = target.audioLoopLengthBeats;

        // Not undo state at all: the save-time plugin snapshot, and which
        // input a switch is playing right now. The live values stay.
        predicted.pluginState = target.pluginState;
        predicted.midiSwitchActiveInput = target.midiSwitchActiveInput;
        predicted.midiSwitchQueuedInput = target.midiSwitchQueuedInput;
        predicted.audioSwitchActiveInput = target.audioSwitchActiveInput;
        predicted.audioSwitchQueuedInput = target.audioSwitchQueuedInput;

        // Only values and exposure. A param added, removed or reshaped
        // keeps differing, which sends the step to the full rebuild.
        if (predicted.params.size() == target.params.size())
            for (size_t i = 0; i < predicted.params.size(); ++i)
                if (predicted.params[i].id == target.params[i].id)
                {
                    predicted.params[i].defaultValue = target.params[i].defaultValue;
                    predicted.params[i].exposed = target.params[i].exposed;
                }
    }

    // A record-arm toggle opens or closes take files in
    // ProjectController::setParam, which an undo must not replay. Those
    // steps keep the full rebuild they always had.
    bool isRecordArmParam (NodeKind kind, uint32_t paramId)
    {
        if (kind == NodeKind::MidiRecorder)
            return paramId == MidiRecorderProcessor::armParamId;
        if (kind == NodeKind::PianoRoll)
            return paramId == PianoRollProcessor::armParamId;
        if (kind == NodeKind::Mixer)
            return paramId > MixerProcessor::recordArmParamBase
                   && paramId <= MixerProcessor::recordArmParamBase + (uint32_t) MixerProcessor::maxInputs;
        return false;
    }
}

std::optional<ProjectController::NodeUndoPlan> ProjectController::planNodeUndo (NodeId id, bool structural)
{
    const auto* current = graphModel.getNodeDescriptor (id);
    auto target = projectState.getNodeDescriptorFromTree (id);
    if (current == nullptr || ! target.has_value() || current->kind != target->kind)
        return std::nullopt;

    const auto kind = current->kind;
    if (kind == NodeKind::Recorder || kind == NodeKind::Resampler)
        return std::nullopt;

    // The persisted form is the one complete definition of a node's
    // state, so comparing it catches any field this delta doesn't know
    // about, including ones added after it was written.
    auto predicted = *current;
    copyNodeUndoDeltaFields (predicted, *target, structural);
    if (! ProjectState::nodeDescriptorToValueTree (predicted)
              .isEquivalentTo (ProjectState::nodeDescriptorToValueTree (*target)))
        return std::nullopt;

    NodeUndoPlan plan;

    // Same size and ids in the same order: the comparison above
    // guarantees it.
    for (size_t i = 0; i < current->params.size(); ++i)
    {
        const auto& before = current->params[i];
        const auto& after = target->params[i];

        if (before.defaultValue != after.defaultValue)
        {
            if (isRecordArmParam (kind, after.id))
                return std::nullopt;

            // A Drum Kit pad's Reverse swaps its buffer, which only the
            // full rebuild's reloadLiveDrumKitNodes() redoes.
            if (kind == NodeKind::DrumKit)
                if (const auto decoded = DrumKitProcessor::decodeParamId (after.id);
                    decoded.has_value() && decoded->local == DrumKitProcessor::reverseLocal)
                    return std::nullopt;
            plan.paramValues.emplace_back (after.id, after.defaultValue);
        }

        if (before.exposed != after.exposed)
            plan.paramExposed.emplace_back (after.id, after.exposed);
    }

    plan.audioThreadOnly = current->audioThreadOnly != target->audioThreadOnly;

    if (current->midiNotes != target->midiNotes || current->patternLengthBeats != target->patternLengthBeats)
    {
        if (kind != NodeKind::PianoRoll && kind != NodeKind::Sequencer && kind != NodeKind::MidiRecorder
            && kind != NodeKind::DrumPattern)
            return std::nullopt;
        plan.pattern = true;
    }

    // The setters refuse a curve too short to draw, so such a step
    // can't be applied here.
    if (current->curvePoints != target->curvePoints)
    {
        const bool applicable = (kind == NodeKind::CurveLfo && ! target->curvePoints.empty())
                                || (kind == NodeKind::Saturation && target->curvePoints.size() >= 2);
        if (! applicable)
            return std::nullopt;
        plan.curve = true;
    }

    if (current->oscillatorWaveform != target->oscillatorWaveform)
    {
        if (kind != NodeKind::Oscillator || target->oscillatorWaveform.empty())
            return std::nullopt;
        plan.waveform = true;
    }

    // Decoded now, into sampleDecodeCache, so a missing or unreadable
    // file refuses here rather than after other nodes changed. A full
    // rebuild leaves such a node silent, which keeping the old sample
    // playing would not match.
    if (current->samplePath != target->samplePath || current->sampleFileName != target->sampleFileName)
    {
        const juce::File file (target->samplePath);
        if (! nodeKindHoldsSample (kind) || target->samplePath.isEmpty() || ! file.existsAsFile()
            || ! decodeSampleCached (file).has_value())
            return std::nullopt;
        plan.sample = true;
    }

    if (current->audioLoopTracks != target->audioLoopTracks
        || current->audioLoopLengthBeats != target->audioLoopLengthBeats)
    {
        if (kind != NodeKind::AudioLoop || dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (id)) == nullptr)
            return std::nullopt;
        plan.audioLoop = true;
    }


    plan.parentGroup = current->parentGroupId != target->parentGroupId;
    plan.freeze = current->frozenBy != target->frozenBy || current->freezeFile != target->freezeFile
                  || current->freezeStartBeats != target->freezeStartBeats
                  || current->freezeLengthBeats != target->freezeLengthBeats
                  || current->freezeStartBar != target->freezeStartBar || current->freezeBars != target->freezeBars;

    plan.target = std::move (*target);
    return plan;
}

void ProjectController::applyNodeUndoPlan (const NodeUndoPlan& plan)
{
    const auto& t = plan.target;
    const auto id = t.id;

    graphModel.restoreDisplayState (id, t);

    for (const auto& [paramId, value] : plan.paramValues)
        graphModel.setParam (id, paramId, value);
    for (const auto& [paramId, exposed] : plan.paramExposed)
        graphModel.setParamExposed (id, paramId, exposed);

    if (plan.audioThreadOnly)
        graphModel.setNodeAudioThreadOnly (id, t.audioThreadOnly);

    if (plan.pattern)
    {
        if (t.kind == NodeKind::PianoRoll)
            graphModel.setPianoRollPattern (id, t.midiNotes, t.patternLengthBeats);
        else if (t.kind == NodeKind::Sequencer)
            graphModel.setSequencerPattern (id, t.midiNotes, t.patternLengthBeats);
        else if (t.kind == NodeKind::DrumPattern)
            graphModel.setDrumPattern (id, t.midiNotes, t.patternLengthBeats);
        else
            graphModel.setMidiRecorderPattern (id, t.midiNotes, t.patternLengthBeats);
    }

    if (plan.curve)
    {
        if (t.kind == NodeKind::CurveLfo)
            graphModel.setCurveLfoPoints (id, t.curvePoints);
        else
            graphModel.setSaturationCurve (id, t.curvePoints);
    }

    if (plan.waveform)
        graphModel.setOscillatorWaveform (id, t.oscillatorWaveform);

    if (plan.sample)
    {
        (void) loadSampleLive (id, juce::File (t.samplePath));   // a cache hit, decoded while planning
        graphModel.setSamplerSample (id, t.samplePath, t.sampleFileName);
    }

    if (plan.audioLoop)
    {
        if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (id)))
            audioLoop->setTracks (resolveAudioLoopTracks (t.audioLoopTracks), t.audioLoopLengthBeats);
        graphModel.setAudioLoopTracks (id, t.audioLoopTracks, t.audioLoopLengthBeats);
    }

    if (plan.parentGroup)
        graphModel.setNodeParentGroup (id, t.parentGroupId);

    // frozenBy first: clearing it also clears the freeze info, which a node
    // that stays a target then gets back. The caller swaps players after.
    if (plan.freeze)
    {
        graphModel.setNodeFrozenBy (id, t.frozenBy);
        if (t.frozenBy == id)
            graphModel.setFreezeInfo (id, t.freezeFile, t.freezeStartBeats, t.freezeLengthBeats, t.freezeStartBar, t.freezeBars);
    }
}

bool ProjectController::tryApplyNodeUndoDelta (const TouchedNodeTracker& touched)
{
    // Plan every node and edge first. Any refusal returns before the graph
    // is touched, so the full rebuild starts from the pre-undo graph.
    std::vector<NodeUndoPlan> plans;
    plans.reserve (touched.touchedNodeIds.size());

    for (const auto id : touched.touchedNodeIds)
    {
        auto plan = planNodeUndo (id, false);
        if (! plan.has_value())
            return false;
        plans.push_back (std::move (*plan));
    }

    struct EdgePlan
    {
        EdgeId id;
        float amount;
        bool unipolar;
        bool amountChanged, unipolarChanged;
    };
    std::vector<EdgePlan> edgePlans;

    for (const auto edgeId : touched.changedEdgeIds)
    {
        const auto* current = graphModel.getEdge (edgeId);
        const auto target = projectState.getEdgeFromTree (edgeId);
        if (current == nullptr || ! target.has_value() || current->fromNode != target->fromNode
            || current->fromPort != target->fromPort || current->toNode != target->toNode
            || current->toPort != target->toPort)
            return false;

        edgePlans.push_back ({ edgeId, target->amount, target->unipolar,
                               current->amount != target->amount, current->unipolar != target->unipolar });
    }

    // Apply. Params go before kind state, the order a forward edit like
    // setSequencerRate uses.
    const auto renderBatch = graphModel.batchLiveGraphChanges();

    for (const auto& plan : plans)
        applyNodeUndoPlan (plan);

    for (const auto& edge : edgePlans)
    {
        if (edge.amountChanged)
            graphModel.setEdgeAmount (edge.id, edge.amount);
        if (edge.unipolarChanged)
            graphModel.setEdgeUnipolar (edge.id, edge.unipolar);
    }

    if (touched.tempoChanged)
        graphModel.getTransportState().setTempo (projectState.getTempo());

    return true;
}

bool ProjectController::tryApplyPartialRebuild (double sampleRate, int blockSize, const TouchedNodeTracker& touched)
{
    const auto renderBatch = graphModel.batchLiveGraphChanges();

    // Every node the tree holds, in tree order (the order loadInto adds in).
    std::vector<NodeId> treeOrder;
    std::unordered_set<NodeId> treeIds;
    std::vector<EdgeId> treeEdgeIds;
    for (const auto& child : projectState.getTree())
    {
        if (child.getType() == juce::Identifier ("Node"))
        {
            const auto id = static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id")));
            treeOrder.push_back (id);
            treeIds.insert (id);
        }
        else if (child.getType() == juce::Identifier ("Edge"))
        {
            treeEdgeIds.push_back (static_cast<EdgeId> (static_cast<int64_t> (child.getProperty ("edgeId"))));
        }
    }

    // Untouched nodes matched the tree before this step and the step left
    // them alone, so they keep their processors as they are. Touched
    // survivors are applied in place, keep a running plugin, or are rebuilt.
    std::unordered_set<NodeId> removed, rebuilt, added;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (treeIds.count (id) == 0)
            removed.insert (id);
    for (const auto id : treeOrder)
        if (graphModel.getNodeDescriptor (id) == nullptr)
            added.insert (id);

    std::vector<NodeUndoPlan> plans;
    std::vector<NodeDescriptor> keptPlugins;
    for (const auto id : touched.touchedNodeIds)
    {
        const auto* live = graphModel.getNodeDescriptor (id);
        if (live == nullptr || treeIds.count (id) == 0)
            continue;   // added or removed, handled above

        if (auto plan = planNodeUndo (id, true))
        {
            plans.push_back (std::move (*plan));
            continue;
        }

        const auto treeDesc = projectState.getNodeDescriptorFromTree (id);
        if (treeDesc.has_value() && live->kind == NodeKind::PluginInstance && graphModel.getLiveProcessor (id) != nullptr
            && ! (live->sandboxed && hasPluginCrashed (id)) && canKeepLivePlugin (*live, *treeDesc))
            keptPlugins.push_back (*treeDesc);
        else
            rebuilt.insert (id);
    }

    // A Group's outside edges are wired through its GroupInput and
    // GroupOutput children; rebuilding one leaves the Group's own edges
    // pointing at a graph node that was torn down.
    std::unordered_set<NodeId> groupsToRewire;
    const auto noteBoundaryOf = [&groupsToRewire] (const NodeDescriptor& d)
    {
        if (d.kind == NodeKind::GroupInput || d.kind == NodeKind::GroupOutput)
            groupsToRewire.insert (d.parentGroupId);
    };

    for (const auto ids : { &removed, &rebuilt })
        for (const auto id : *ids)
        {
            if (const auto* d = graphModel.getNodeDescriptor (id))
                noteBoundaryOf (*d);
            pluginGuiManager.closeEditor (id);
            graphModel.removeNode (id);
        }

    for (const auto& plan : plans)
        applyNodeUndoPlan (plan);

    // A kept plugin gets the tree's descriptor over its running instance,
    // as GraphModel::clear()'s keep set does, then only the params the
    // tree disagrees with.
    for (const auto& desc : keptPlugins)
    {
        const auto before = graphModel.getNodeDescriptor (desc.id)->params;
        graphModel.addNode (desc);
        for (const auto& param : desc.params)
        {
            const auto old = std::find_if (before.begin(), before.end(),
                                           [&param] (const ParamDescriptor& p) { return p.id == param.id; });
            if (old == before.end() || old->defaultValue != param.defaultValue)
                graphModel.setParam (desc.id, param.id, param.defaultValue);
        }
    }

    std::unordered_set<NodeId> fresh;   // nodes with a new processor
    for (const auto id : treeOrder)
    {
        if (added.count (id) == 0 && rebuilt.count (id) == 0)
            continue;
        if (auto desc = projectState.getNodeDescriptorFromTree (id))
        {
            noteBoundaryOf (*desc);
            graphModel.addNode (std::move (*desc));
            fresh.insert (id);
        }
    }

    // Edges: drop what the tree no longer has (or has re-pointed), update
    // amounts in place, restore the rest.
    bool allEdgesRestored = true;
    std::vector<EdgeId> liveEdgeIds;
    for (const auto& [id, edge] : graphModel.getAllEdges())
        liveEdgeIds.push_back (id);

    for (const auto id : liveEdgeIds)
    {
        const auto* current = graphModel.getEdge (id);
        const auto target = projectState.getEdgeFromTree (id);
        if (current == nullptr)
            continue;
        if (! target.has_value() || current->fromNode != target->fromNode || current->fromPort != target->fromPort
            || current->toNode != target->toNode || current->toPort != target->toPort)
        {
            graphModel.disconnect (id);
            continue;
        }
        if (current->amount != target->amount)
            graphModel.setEdgeAmount (id, target->amount);
        if (current->unipolar != target->unipolar)
            graphModel.setEdgeUnipolar (id, target->unipolar);
    }

    bool restoredAny = false;
    for (const auto id : treeEdgeIds)
    {
        if (graphModel.getEdge (id) != nullptr)
            continue;
        const auto e = projectState.getEdgeFromTree (id);
        if (! e.has_value() || ! graphModel.restoreEdge (id, e->fromNode, e->fromPort, e->toNode, e->toPort, e->amount,
                                                          e->unipolar, true))
            allEdgesRestored = false;
        restoredAny = true;
    }
    if (restoredAny)
        graphModel.rejectIllegalCyclesAfterBatchRestore();

    for (const auto id : treeEdgeIds)
        if (graphModel.getEdge (id) == nullptr)
            allEdgesRestored = false;

    graphModel.rewireEdgesTouching (groupsToRewire);
    graphModel.getTransportState().setTempo (projectState.getTempo());

    // Side state, only for nodes that got a new processor.
    reloadLivePluginNodes (sampleRate, blockSize, {}, touched.touchedNodeIds);
    reloadLiveSamplerNodes (&fresh);
    reloadLiveDrumKitNodes (&fresh);
    reloadLiveAudioLoopNodes (&fresh);
    reloadLivePianoInputNodes (&fresh);
    reloadLiveMidiOutputNodes (&fresh);
    reloadLiveResamplerNodes (&fresh);

    // Freezes: a rebuilt member or target, or one frozen or unfrozen in
    // place.
    std::unordered_set<NodeId> freezeTouched = fresh;
    for (const auto& plan : plans)
        if (plan.freeze)
            freezeTouched.insert (plan.target.id);
    reloadLiveFreezes (&freezeTouched);

    publishNodeArrangementModes();
    return allEdgesRestored;
}

bool ProjectController::canUndo() const { return projectState.canUndo(); }
bool ProjectController::canRedo() const { return projectState.canRedo(); }

} // namespace loom
