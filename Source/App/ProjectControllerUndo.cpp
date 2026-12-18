// Undo/redo: full rebuild, per-node delta fast path,
// and partial rebuild between.

#include "ProjectController.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Persistence/ProjectStateIds.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace loom
{

namespace
{
    // Live plugin states before the resync; the tree's are stale.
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

    // The tree's blob dates from the last save.
    // Call before any processor is destroyed.
    void keepLivePluginPatches (const GraphModel& graphModel, ProjectState& projectState, TouchedNodeTracker& touched)
    {
        for (const auto id : touched.touchedNodeIds)
        {
            const auto* desc = graphModel.getNodeDescriptor (id);
            if (desc == nullptr || desc->kind != NodeKind::PluginInstance)
                continue;

            auto* live = graphModel.getLiveProcessor (id);
            if (live == nullptr)
                continue;

            juce::MemoryBlock state;
            live->getStateInformation (state);
            if (state.isEmpty())
                continue;

            if (const auto target = projectState.getNodeDescriptorFromTree (id);
                target.has_value() && target->pluginIdentifier == desc->pluginIdentifier)
                projectState.setPluginState (id, state);

            for (auto& removed : touched.removedNodeTrees)
                if (static_cast<NodeId> (static_cast<int64_t> (removed.getProperty (VT::id))) == id
                    && removed.getProperty (VT::pluginId).toString() == desc->pluginIdentifier)
                    removed.setProperty (VT::pluginState, state, nullptr);
        }
    }

    // Keep a live plugin only if all match:
    // plugin, mode, buses and ports.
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
    dropRecordingTakes();   // undo during a record run drops takes.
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
    // Tracker scoped to this one call.
    // So it knows exactly which nodes changed.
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

    // Fast path: arrangement-only steps touch no node.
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

    // Fast path: continuous params and positions only.
    // Rebuilding would reload every plugin.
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

    keepLivePluginPatches (graphModel, projectState, touchedTracker);

    // Second path: top-level node and edge adds/removes.
    // Kinds with live side state take the full path.
    // Eligibility is decided before any mutation.
    if (touchedTracker.onlyTopLevelNodesAndEdges
        && (! touchedTracker.addedNodeIds.empty() || ! touchedTracker.removedNodeIds.empty()
            || ! touchedTracker.addedEdgeIds.empty() || ! touchedTracker.removedEdgeIds.empty()))
    {
        // A catalogue drop's step adds and replaces.
        // If gone from the tree, it's a plain removal.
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
                eligible = false; // replaceNode removes and re-adds the same id.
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

            // Rejected edges fall through to the full path.
            if (allEdgesRestored)
            {
                restoreMovedNodePositions();
                return;
            }
        }
    }

    // Third path: in-place node, amount and tempo changes.
    // Root adds/removes qualify only as replacements.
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

    // Fourth path: partial rebuild, keeping untouched processors.
    if (tryApplyPartialRebuild (sampleRate, blockSize, touchedTracker))
        return;

    juce::Logger::writeToLog ("ProjectController::undoOrRedo: the partial rebuild could not restore every edge, "
                              "rebuilding the whole graph");
    lastUndoOutcome.fullRebuild = true;

    // Full rebuild. Unchanged plugins keep running instances.
    // Crashed sandboxes are not kept, so undo revives them.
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

    // Close editors only for plugins not kept.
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

    // Push only params the restored tree disagrees with.
    // Rewriting others could clobber derived plugin state.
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
    // What differs after this can't be applied in place.
    void copyNodeUndoDeltaFields (NodeDescriptor& predicted, const NodeDescriptor& target, bool structural)
    {
        // Group moves and freezes don't touch processors.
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

        // Not undo state; keep the live values.
        predicted.pluginState = target.pluginState;
        predicted.midiSwitchActiveInput = target.midiSwitchActiveInput;
        predicted.midiSwitchQueuedInput = target.midiSwitchQueuedInput;
        predicted.audioSwitchActiveInput = target.audioSwitchActiveInput;
        predicted.audioSwitchQueuedInput = target.audioSwitchQueuedInput;

        // Only values and exposure; shape changes still differ.
        if (predicted.params.size() == target.params.size())
            for (size_t i = 0; i < predicted.params.size(); ++i)
                if (predicted.params[i].id == target.params[i].id)
                {
                    predicted.params[i].defaultValue = target.params[i].defaultValue;
                    predicted.params[i].exposed = target.params[i].exposed;
                }
    }

    bool sameSavedForm (const NodeDescriptor& a, const NodeDescriptor& b)
    {
        return ProjectState::nodeDescriptorToValueTree (a).isEquivalentTo (ProjectState::nodeDescriptorToValueTree (b));
    }

    // Drops mapped Control In ports and the mappings.
    NodeDescriptor withoutModPorts (NodeDescriptor d)
    {
        std::set<PortId> mapped;
        for (auto& p : d.params)
            if (p.mappedControlPort.has_value())
                mapped.insert (*std::exchange (p.mappedControlPort, std::nullopt));

        d.ports.erase (std::remove_if (d.ports.begin(), d.ports.end(), [&mapped] (const PortDescriptor& p)
                                       { return p.kind == PortKind::Control && p.direction == PortDirection::In
                                                && mapped.count (p.id) != 0; }),
                       d.ports.end());
        return d;
    }

    // Kinds whose port count changes at runtime.
    // Others may differ only in mod ports.
    bool canReshapeLive (const NodeDescriptor& predicted, const NodeDescriptor& target)
    {
        switch (target.kind)
        {
            case NodeKind::Mixer:
            case NodeKind::Macro:
            case NodeKind::Math:
            case NodeKind::ButtonMacro:
            case NodeKind::MidiSplitter:
            case NodeKind::AudioLoop:
                return true;
            case NodeKind::PluginInstance:
                return false;
            default:
                return sameSavedForm (withoutModPorts (predicted), withoutModPorts (target));
        }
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

    // Compare persisted forms, catching unknown fields too.
    auto predicted = *current;
    copyNodeUndoDeltaFields (predicted, *target, structural);

    // Shape changes need the partial rebuild's edge restore.
    NodeUndoPlan plan;
    if (! sameSavedForm (predicted, *target))
    {
        if (! structural || ! canReshapeLive (predicted, *target))
            return std::nullopt;

        predicted.ports = target->ports;
        predicted.params = target->params;
        predicted.buttonMacroButtons = target->buttonMacroButtons;
        if (! sameSavedForm (predicted, *target))
            return std::nullopt;
        plan.reshape = true;
    }

    for (auto& after : target->params)
    {
        const auto before = std::find_if (current->params.begin(), current->params.end(),
                                          [&after] (const ParamDescriptor& p) { return p.id == after.id; });
        const bool existed = before != current->params.end();

        // Arm stays live; the tree learns the live value.
        if (ProjectState::isRecordArmParam (kind, after.id))
        {
            const auto live = existed ? before->defaultValue : 0.0f;
            if (after.defaultValue != live)
                plan.armWriteBack.emplace_back (after.id, live);
            after.defaultValue = live;
            continue;
        }

        if (! existed || before->defaultValue != after.defaultValue)
        {
            plan.paramValues.emplace_back (after.id, after.defaultValue);

            if (kind == NodeKind::DrumKit)
                if (const auto decoded = DrumKitProcessor::decodeParamId (after.id);
                    decoded.has_value() && decoded->local == DrumKitProcessor::reverseLocal)
                    plan.reversedPads.push_back (decoded->pad);
        }

        if (existed && ! plan.reshape && before->exposed != after.exposed)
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

    // Setters refuse too-short curves.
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

    // Decode now, so bad files refuse before mutating.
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

    if (plan.reshape)
        graphModel.reshapeNode (id, t);

    for (const auto& [paramId, value] : plan.paramValues)
        graphModel.setParam (id, paramId, value);
    for (const auto& [paramId, exposed] : plan.paramExposed)
        graphModel.setParamExposed (id, paramId, exposed);
    for (const auto pad : plan.reversedPads)
        (void) pushDrumPadLive (id, pad);
    for (const auto& [paramId, value] : plan.armWriteBack)
        projectState.setParamNoTransaction (id, paramId, value);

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
        (void) loadSampleLive (id, juce::File (t.samplePath));   // cache hit, decoded while planning.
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

    // frozenBy first, since clearing it clears freeze info.
    if (plan.freeze)
    {
        graphModel.setNodeFrozenBy (id, t.frozenBy);
        if (t.frozenBy == id)
            graphModel.setFreezeInfo (id, t.freezeFile, t.freezeStartBeats, t.freezeLengthBeats, t.freezeStartBar, t.freezeBars);
    }
}

bool ProjectController::tryApplyNodeUndoDelta (const TouchedNodeTracker& touched)
{
    // Plan everything first; refusals mutate nothing.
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

    // Params go before kind state, like forward edits.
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

    // Every tree node, in loadInto's add order.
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

    // Untouched nodes keep processors; others vary.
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
            continue;   // added or removed, handled above.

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

    // Rebuilding group I/O nodes breaks the Group's edges.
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

    // Kept plugins get the tree's descriptor, then params.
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

    std::unordered_set<NodeId> fresh;   // nodes with a new processor.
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

    // Drop stale edges, update amounts, restore the rest.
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

    // The kept patch predates any params this step reverted.
    for (const auto& [nodeId, paramId] : touched.changedParams)
        if (rebuilt.count (nodeId) != 0)
            if (const auto* desc = graphModel.getNodeDescriptor (nodeId);
                desc != nullptr && desc->kind == NodeKind::PluginInstance)
                for (const auto& param : desc->params)
                    if (param.id == paramId)
                        graphModel.setParam (nodeId, paramId, param.defaultValue);

    reloadLiveSamplerNodes (&fresh);
    reloadLiveDrumKitNodes (&fresh);
    reloadLiveAudioLoopNodes (&fresh);
    reloadLivePianoInputNodes (&fresh);
    reloadLiveMidiOutputNodes (&fresh);
    reloadLiveResamplerNodes (&fresh);

    // Freezes of rebuilt or toggled members and targets.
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
