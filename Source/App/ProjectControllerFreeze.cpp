// Subgraph freeze: ProjectController's half. Kept out of ProjectController.cpp,
// which is large enough already. See ProjectController.h's "Subgraph freeze"
// section for the feature, FreezeRenderer for the render and GraphModel for
// the live graph side.

#include "ProjectController.h"

#include "FreezeRenderer.h"
#include "GraphStateSerialization.h"
#include "../Nodes/FreezeProcessors.h"

namespace loom
{

namespace
{
    // Kinds whose sound comes from outside the graph. An offline render runs
    // with the device detached, so it would freeze them as silence.
    bool takesLiveInput (NodeKind kind)
    {
        return kind == NodeKind::Input || kind == NodeKind::HardwareInput || kind == NodeKind::PianoInput;
    }

    juce::String freezeLabel (const NodeDescriptor& d)
    {
        if (d.name.isNotEmpty())
            return d.name;
        if (d.pluginName.isNotEmpty())
            return d.pluginName;
        const auto kind = graphwire::nodeKindName (d.kind);
        return kind.substring (0, 1).toUpperCase() + kind.substring (1);
    }
}

bool ProjectController::isNodeFrozen (NodeId id) const
{
    const auto* d = graphModel.getNodeDescriptor (id);
    return d != nullptr && d->isFrozen();
}

bool ProjectController::freezeLocksEdge (NodeId from, NodeId to) const
{
    if (isNodeFrozen (to))
        return true;

    const auto* source = graphModel.getNodeDescriptor (from);
    return source != nullptr && source->isFrozen() && source->frozenBy != from;
}

bool ProjectController::freezeLocksParam (NodeId id, uint32_t paramId) const
{
    // Bounded: mirrors nest at most as deep as groups do.
    for (int depth = 0; depth < 64; ++depth)
    {
        const auto* d = graphModel.getNodeDescriptor (id);
        if (d == nullptr)
            return false;
        if (d->isFrozen())
            return true;

        const auto param = std::find_if (d->params.begin(), d->params.end(),
                                         [paramId] (const ParamDescriptor& p) { return p.id == paramId; });
        if (param == d->params.end() || ! param->groupExposedFromNode.has_value())
            return false;

        id = *param->groupExposedFromNode;
        paramId = *param->groupExposedFromParam;
    }
    return false;
}

bool ProjectController::refuseFrozenEdit (NodeId id, const char* what) const
{
    if (! isNodeFrozen (id))
        return false;

    juce::Logger::writeToLog ("ProjectController::" + juce::String (what) + ": node " + juce::String (id)
                              + " is frozen, edit refused");
    return true;
}

bool ProjectController::edgeLockedByFreeze (EdgeId id) const
{
    const auto* edge = graphModel.getEdge (id);
    return edge != nullptr && freezeLocksEdge (edge->fromNode, edge->toNode);
}

bool ProjectController::freezeLocksNodeOrContents (NodeId id) const
{
    if (isNodeFrozen (id))
        return true;

    const auto* d = graphModel.getNodeDescriptor (id);
    if (d == nullptr || d->kind != NodeKind::Group)
        return false;

    const auto descendants = collectGroupDescendants (id);
    return std::any_of (descendants.begin(), descendants.end(), [this] (NodeId m) { return isNodeFrozen (m); });
}

std::optional<ProjectController::FreezePlan> ProjectController::planFreeze (NodeId target, int startBar, int bars,
                                                                            juce::String& error) const
{
    const auto* desc = graphModel.getNodeDescriptor (target);
    if (desc == nullptr)
    {
        error = "Unknown node";
        return std::nullopt;
    }

    if (desc->isFrozen())
    {
        error = desc->frozenBy == target ? "This node is already frozen" : "This node is part of a frozen set";
        return std::nullopt;
    }

    if (bars < 1 || bars > maxFreezeBars)
    {
        error = "Length must be 1 to " + juce::String (maxFreezeBars) + " bars";
        return std::nullopt;
    }

    if (startBar < 0)
    {
        error = "The start bar must be 1 or later";
        return std::nullopt;
    }

    if (! graphModel.getFreezeSource (target).has_value())
    {
        error = "This node has no audio output to freeze";
        return std::nullopt;
    }

    FreezePlan plan;
    plan.target = target;
    plan.members = graphModel.computeFreezeSet (target);
    plan.startBar = startBar;
    plan.bars = bars;

    for (const auto id : plan.members)
    {
        const auto* member = graphModel.getNodeDescriptor (id);
        if (member != nullptr && takesLiveInput (member->kind))
        {
            error = freezeLabel (*member) + " takes live input, which a freeze cannot record";
            return std::nullopt;
        }
    }

    const auto& map = graphModel.getTransportState().getActiveTempoMap();
    plan.startBeats = map.beatOfBar (startBar);
    plan.lengthBeats = map.beatOfBar (startBar + bars) - plan.startBeats;

    const auto name = juce::File::createLegalFileName ("Freeze - " + freezeLabel (*desc) + ".wav");
    plan.file = recordingsFolderForCurrentProject().getChildFile (name).getNonexistentSibling (true);
    return plan;
}

bool ProjectController::commitFreeze (const FreezePlan& plan, juce::String& error)
{
    // Bridge calls keep running while the render does. If the set changed
    // under it, the file no longer matches what would be suspended.
    const auto* desc = graphModel.getNodeDescriptor (plan.target);
    if (desc == nullptr || desc->isFrozen() || graphModel.computeFreezeSet (plan.target) != plan.members)
    {
        error = "The graph changed while the freeze was rendering. Try again.";
        return false;
    }

    for (const auto id : plan.members)
        graphModel.setNodeFrozenBy (id, plan.target);
    graphModel.setFreezeInfo (plan.target, plan.file.getFullPathName(), plan.startBeats, plan.lengthBeats,
                              plan.startBar, plan.bars);

    if (! loadFreezePlayer (plan.target))
    {
        for (const auto id : plan.members)
            graphModel.setNodeFrozenBy (id, invalidNodeId);
        error = "Cannot read the frozen audio back from " + plan.file.getFullPathName();
        return false;
    }

    projectState.beginUndoStep();
    for (const auto id : plan.members)
    {
        // A plugin window would let the user edit a locked node.
        pluginGuiManager.closeEditor (id);
        if (const auto* member = graphModel.getNodeDescriptor (id))
            projectState.setNodeFreezeNoTransaction (*member);
    }

    juce::Logger::writeToLog ("Freeze: node " + juce::String ((int64_t) plan.target) + " frozen with "
                              + juce::String ((int) plan.members.size()) + " node(s) -> " + plan.file.getFileName());
    return true;
}

bool ProjectController::unfreezeNode (NodeId target)
{
    const auto* desc = graphModel.getNodeDescriptor (target);
    if (desc == nullptr || ! desc->isFreezeTarget())
        return false;

    std::vector<NodeId> members;
    for (const auto& [id, d] : graphModel.getAllNodes())
        if (d.frozenBy == target)
            members.push_back (id);

    graphModel.setFreezePlayer (target, nullptr);
    for (const auto id : members)
        graphModel.setNodeFrozenBy (id, invalidNodeId);

    projectState.beginUndoStep();
    for (const auto id : members)
        if (const auto* member = graphModel.getNodeDescriptor (id))
            projectState.setNodeFreezeNoTransaction (*member);

    return true;
}

bool ProjectController::loadFreezePlayer (NodeId target)
{
    const auto* desc = graphModel.getNodeDescriptor (target);
    if (desc == nullptr || ! desc->isFreezeTarget())
        return false;

    const juce::File file (desc->freezeFile);
    std::unique_ptr<juce::AudioFormatReader> reader (file.existsAsFile() ? sampleFormatManager.createReaderFor (file)
                                                                          : nullptr);
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0
        || (double) reader->lengthInSamples > FreezeRenderer::maxLoopSeconds * reader->sampleRate + 1.0)
        return false;

    const int length = (int) reader->lengthInSamples;
    FreezeLoop loop;
    loop.audio.setSize ((int) reader->numChannels, length);
    if (! reader->read (&loop.audio, 0, length, 0, true, true))
        return false;

    loop.sampleRate = reader->sampleRate;
    loop.startBeats = desc->freezeStartBeats;
    loop.lengthBeats = desc->freezeLengthBeats;

    // The MIDI and Control Out sidecars, when the render made them. A
    // control file of another length (hand edited, truncated) is ignored
    // rather than played out of step with the audio.
    loop.midi = FreezeRenderer::readMidiSidecar (file, loop.lengthBeats);
    loop.control = FreezeRenderer::readControlSidecar (file);
    if (loop.control.getNumSamples() != length)
        loop.control.setSize (0, 0);
    else
        loop.controlCells = graphModel.getFreezeControlCells (target);

    graphModel.setFreezePlayer (target, std::make_unique<FreezePlayerProcessor> (std::move (loop)));
    return graphModel.hasFreezePlayer (target);
}

void ProjectController::reloadLiveFreezes (const std::unordered_set<NodeId>* only)
{
    // With `only`: the nodes in it, and every freeze target one of them is
    // or belongs to. A target whose player must go (unfrozen in place) loses
    // it here too.
    std::unordered_set<NodeId> targetsInScope;
    if (only != nullptr)
        for (const auto id : *only)
            if (const auto* d = graphModel.getNodeDescriptor (id))
            {
                if (d->isFrozen())
                    targetsInScope.insert (d->frozenBy);
                if (! d->isFreezeTarget() && graphModel.hasFreezePlayer (id))
                    graphModel.setFreezePlayer (id, nullptr);
            }

    std::vector<std::pair<NodeId, NodeId>> frozenBy;
    std::vector<NodeId> targets;
    for (const auto& [id, d] : graphModel.getAllNodes())
    {
        if (only != nullptr && only->count (id) == 0 && targetsInScope.count (id) == 0)
            continue;
        frozenBy.emplace_back (id, d.frozenBy);
        if (d.isFreezeTarget())
            targets.push_back (id);
    }

    // A plugin kept alive across an undo still carries the suspension it had
    // before; this sets every processor from the restored descriptors.
    for (const auto& [id, by] : frozenBy)
        if (by != invalidNodeId)
            graphModel.setNodeFrozenBy (id, by);
        else if (auto* processor = graphModel.getLiveProcessor (id); processor != nullptr && processor->isSuspended())
            graphModel.setNodeFrozenBy (id, invalidNodeId);

    for (const auto target : targets)
        if (! loadFreezePlayer (target))
            juce::Logger::writeToLog ("Freeze: cannot load the frozen audio of node " + juce::String ((int64_t) target)
                                      + ", the set stays frozen and silent until unfrozen");
}

} // namespace loom
