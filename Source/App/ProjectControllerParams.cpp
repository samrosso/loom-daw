// Parameter edits: setParam/previewParam and exposure.
// Also modulation edge amounts and MIDI mappings.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/DrumSynthLayout.h"
#include "../Nodes/LooperProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/RecorderProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Midi/MidiControllerHub.h"

#include <cmath>
#include <unordered_set>

namespace loom
{

void ProjectController::mapParameter (NodeId id, uint32_t paramId, bool exposed)
{
    graphModel.setParamExposed (id, paramId, exposed);

    // Mirror only what GraphModel actually stored.
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    for (const auto& param : desc->params)
    {
        if (param.id == paramId)
        {
            projectState.setParamExposed (id, paramId, param.exposed);
            return;
        }
    }
}

std::optional<ParamDescriptor> ProjectController::setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled)
{
    // Read state before GraphModel drops it, §3.1.
    // Unexposing cascades outward, in one undo step.
    if (! enabled)
    {
        const auto removals = unexposeGroupParamChain (id, paramId);
        if (removals.empty())
            return std::nullopt;

        persistGroupUnexposes (removals, true);
        return removals.back().mirror;   // innermost: the mirror of `(id, paramId)`.
    }

    const auto result = graphModel.setGroupParamExposed (id, paramId, enabled);
    if (! result.has_value())
        return std::nullopt;

    if (const auto* memberDesc = graphModel.getNodeDescriptor (id))
        projectState.addGroupExposedParam (memberDesc->parentGroupId, *result, id, paramId);

    return result;
}

std::vector<ProjectController::GroupUnexpose> ProjectController::unexposeGroupParamChain (NodeId id, uint32_t paramId)
{
    std::vector<GroupUnexpose> removals;

    const auto* memberDesc = graphModel.getNodeDescriptor (id);
    if (memberDesc == nullptr)
        return removals;

    const auto groupId = memberDesc->parentGroupId;
    std::optional<ParamDescriptor> mirror;
    if (const auto* groupDesc = graphModel.getNodeDescriptor (groupId))
        for (const auto& p : groupDesc->params)
            if (p.groupExposedFromNode == id && p.groupExposedFromParam == paramId)
                mirror = p;

    // Outer first, while this mirror still resolves as its source.
    if (mirror.has_value() && mirror->exposedToGroup)
        removals = unexposeGroupParamChain (groupId, mirror->id);

    // Read before GraphModel drops them, §3.1.
    GroupUnexpose removal;
    if (mirror.has_value() && mirror->mappedControlPort.has_value())
        for (const auto& [edgeId, edge] : graphModel.getAllEdges())
            if (edge.toNode == groupId && edge.toPort == *mirror->mappedControlPort)
                removal.mirrorPortEdges.push_back (edgeId);

    const auto removed = graphModel.setGroupParamExposed (id, paramId, false);
    if (! removed.has_value())
        return removals;

    removal.groupId = groupId;
    removal.mirror = mirror.value_or (*removed);
    removal.sourceNodeId = id;
    removal.sourceParamId = paramId;
    removals.push_back (std::move (removal));
    return removals;
}

void ProjectController::persistGroupUnexposes (const std::vector<GroupUnexpose>& removals, bool openTransaction)
{
    bool open = openTransaction;
    for (const auto& r : removals)
    {
        for (const auto edgeId : r.mirrorPortEdges)
        {
            if (std::exchange (open, false))
                projectState.disconnect (edgeId);
            else
                projectState.disconnectNoTransaction (edgeId);
        }

        if (r.mirror.mappedControlPort.has_value())
        {
            if (std::exchange (open, false))
                projectState.removeControlPort (r.groupId, *r.mirror.mappedControlPort, r.mirror.id);
            else
                projectState.removeControlPortNoTransaction (r.groupId, *r.mirror.mappedControlPort, r.mirror.id);
        }

        if (std::exchange (open, false))
            projectState.removeGroupExposedParam (r.groupId, r.mirror.id, r.sourceNodeId, r.sourceParamId);
        else
            projectState.removeGroupExposedParamNoTransaction (r.groupId, r.mirror.id, r.sourceNodeId, r.sourceParamId);
    }
}

std::optional<PortDescriptor> ProjectController::setControlTarget (NodeId id, uint32_t paramId, bool enabled)
{
    if (refuseFrozenEdit (id, "setControlTarget"))
        return std::nullopt;

    // Note wired edges first; mirror only on success.
    // A refused disable must keep the tree's edge.
    // Else undo later loses it.
    std::vector<EdgeId> wiredIntoPort;
    if (! enabled)
    {
        if (const auto* desc = graphModel.getNodeDescriptor (id))
        {
            std::optional<PortId> portId;
            for (const auto& p : desc->params)
                if (p.id == paramId)
                    portId = p.mappedControlPort;

            if (portId.has_value())
                for (const auto& [edgeId, edge] : graphModel.getAllEdges())
                    if (edge.toNode == id && edge.toPort == *portId)
                        wiredIntoPort.push_back (edgeId);
        }
    }

    const auto result = graphModel.setControlTarget (id, paramId, enabled);
    if (! result.has_value())
        return std::nullopt;

    for (const auto edgeId : wiredIntoPort)
        projectState.disconnect (edgeId);

    if (enabled)
        projectState.addControlPort (id, *result, paramId);
    else
        projectState.removeControlPort (id, result->id, paramId);

    return result;
}

void ProjectController::setEdgeAmount (EdgeId id, float amount)
{
    if (edgeLockedByFreeze (id))
        return;

    graphModel.setEdgeAmount (id, amount);

    // Mirror the stored, clamped value.
    if (const auto* edge = graphModel.getEdge (id))
        projectState.setEdgeAmount (id, edge->amount);
}

void ProjectController::previewEdgeAmount (EdgeId id, float amount)
{
    if (edgeLockedByFreeze (id))
        return;

    graphModel.previewEdgeAmount (id, amount);
}

void ProjectController::setEdgeUnipolar (EdgeId id, bool unipolar)
{
    if (edgeLockedByFreeze (id))
        return;

    graphModel.setEdgeUnipolar (id, unipolar);

    if (const auto* edge = graphModel.getEdge (id))
        projectState.setEdgeUnipolar (id, edge->unipolar);
}

void ProjectController::previewParam (NodeId id, uint32_t paramId, float value)
{
    if (freezeLocksParam (id, paramId))
        return;

    // Looper actions are presses: fire, then reset to 0.
    // Excluded from automation recording.
    if (LooperProcessor::isActionParam (paramId))
        if (const auto* desc = graphModel.getNodeDescriptor (id); desc != nullptr && desc->kind == NodeKind::Looper)
        {
            graphModel.setParam (id, paramId, value);
            graphModel.setParam (id, paramId, 0.0f);
            return;
        }

    // A live knob move detaches or records automation.
    const auto fractionBefore = recordableFractionBefore (id, paramId);
    graphModel.setParam (id, paramId, value);
    onManualParamEdit (id, paramId, fractionBefore);

    // Section's side effect lives in setParam().
    // MIDI jump mode only calls this preview path.
    // So handle it here, only on index changes.
    if (paramId != ResamplerPlaybackProcessor::sectionParamId)
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return;

    const int index = (int) std::lround (value);
    if (index != desc->resamplerSelectedSection)
        juce::ignoreUnused (setResamplerSection (id, index));
}

namespace
{
    // One MIDI step: pickup's catch-up and desync tolerance.
    constexpr float midiTakeoverEpsilon = 1.0f / 127.0f;
}

// Fraction to apply for this message, per takeover mode.
// nullopt means ignore, i.e. pickup not caught up.
std::optional<float> ProjectController::resolveMidiTakeoverFraction (
    MidiTakeoverMode mode, MidiTakeoverState& state, float currentLiveFraction, float incomingFraction)
{
    // Something else moved the target: pick up again.
    const bool desynced = state.hasLastAppliedFraction
                           && std::fabs (currentLiveFraction - state.lastAppliedFraction) > midiTakeoverEpsilon;
    if (desynced)
    {
        state.pickedUp = false;
        state.hasScaleAnchor = false;
    }

    if (mode == MidiTakeoverMode::pickup)
    {
        if (! state.pickedUp)
        {
            const bool closeEnough = std::fabs (incomingFraction - currentLiveFraction) <= midiTakeoverEpsilon;
            const bool crossed = state.hasLastRawFraction
                                  && ((state.lastRawFraction < currentLiveFraction) != (incomingFraction < currentLiveFraction));

            state.lastRawFraction = incomingFraction;
            state.hasLastRawFraction = true;

            if (! closeEnough && ! crossed)
                return std::nullopt;

            state.pickedUp = true;
        }

        return incomingFraction;
    }

    if (mode == MidiTakeoverMode::scale)
    {
        if (! state.hasScaleAnchor)
        {
            state.scaleAnchorRawFraction = incomingFraction;
            state.scaleAnchorTargetFraction = currentLiveFraction;
            state.hasScaleAnchor = true;
        }

        const float anchorRaw = state.scaleAnchorRawFraction;
        const float anchorTarget = state.scaleAnchorTargetFraction;
        float resolved;

        // Line from anchor to `(0, 0)` or `(1, 1)`.
        // Both reach extremes together, with no dead zone.
        // Neither division can hit zero here.
        if (std::fabs (incomingFraction - anchorRaw) < 1.0e-6f)
            resolved = anchorTarget;
        else if (incomingFraction > anchorRaw)
            resolved = anchorTarget + (incomingFraction - anchorRaw) / (1.0f - anchorRaw) * (1.0f - anchorTarget);
        else
            resolved = anchorTarget + (incomingFraction - anchorRaw) / (0.0f - anchorRaw) * (0.0f - anchorTarget);

        return juce::jlimit (0.0f, 1.0f, resolved);
    }

    return incomingFraction;   // jump.
}

std::optional<float> ProjectController::applyMidiMappingValue (const MidiMapping& mapping, float normalizedValue)
{
    const auto* desc = graphModel.getNodeDescriptor (mapping.targetNodeId);
    if (desc == nullptr)
        return std::nullopt;

    const ParamDescriptor* param = nullptr;
    for (const auto& p : desc->params)
    {
        if (p.id == mapping.targetParamId)
        {
            param = &p;
            break;
        }
    }

    if (param == nullptr)
        return std::nullopt;

    float fractionToApply = normalizedValue;

    // Relative and momentary values apply directly.
    if (! mapping.relative && ! mapping.momentary)
    {
        const float rangeSpan = param->range.getEnd() - param->range.getStart();
        const float currentLiveFraction = rangeSpan > 0.0f
            ? juce::jlimit (0.0f, 1.0f, (param->defaultValue - param->range.getStart()) / rangeSpan)
            : 0.0f;

        const auto resolved = resolveMidiTakeoverFraction (
            mapping.takeoverMode, midiTakeoverState[mapping.id], currentLiveFraction, normalizedValue);

        if (! resolved)
            return std::nullopt;   // pickup: hardware hasn't caught up yet.

        fractionToApply = *resolved;
    }

    const float rawValue = param->range.getStart() + fractionToApply * (param->range.getEnd() - param->range.getStart());
    previewParam (mapping.targetNodeId, mapping.targetParamId, rawValue);

    // Mirror the stored value; re-fetch after mutating.
    desc = graphModel.getNodeDescriptor (mapping.targetNodeId);
    if (desc == nullptr)
        return std::nullopt;

    for (const auto& p : desc->params)
    {
        if (p.id != mapping.targetParamId)
            continue;

        if (! mapping.relative && ! mapping.momentary)
        {
            // Recorded in every mode, as desync reference.
            auto& state = midiTakeoverState[mapping.id];
            const float span = p.range.getEnd() - p.range.getStart();
            state.lastAppliedFraction = span > 0.0f
                ? juce::jlimit (0.0f, 1.0f, (p.defaultValue - p.range.getStart()) / span)
                : 0.0f;
            state.hasLastAppliedFraction = true;
        }

        return p.defaultValue;
    }

    return std::nullopt;
}

void ProjectController::updateMidiMappingSourceValue (uint32_t mappingId, float normalizedValue,
                                                      NodeId targetNodeId, uint32_t targetParamId)
{
    const bool hasTarget = targetNodeId != invalidNodeId;
    const auto fractionBefore = hasTarget ? recordableFractionBefore (targetNodeId, targetParamId) : std::nullopt;

    // Bipolar, like every other Control source.
    const float bipolar = 2.0f * normalizedValue - 1.0f;
    graphModel.getModulationRouter().getOrCreateMidiHeldValueCell (mappingId)->store (bipolar, std::memory_order_release);

    // Automation record: a mapped CC is a hand on the knob.
    if (hasTarget)
        onManualParamEdit (targetNodeId, targetParamId, fractionBefore);
}

void ProjectController::syncMidiModulationRoutes (const std::vector<MidiMapping>& mappings)
{
    std::vector<GraphModel::MidiModulationRoute> routes;
    routes.reserve (mappings.size());
    midiDepthRoutes.clear();

    for (const auto& mapping : mappings)
    {
        // Only param targets use the router.
        // MidiBridge calls the other targets directly.
        if (mapping.targetKind != MidiMappingTargetKind::param)
            continue;

        GraphModel::MidiModulationRoute route;
        route.mappingId = mapping.id;
        route.targetNodeId = mapping.targetNodeId;
        route.targetParamId = mapping.targetParamId;
        route.amount = mapping.amount;
        route.unipolar = mapping.unipolar;
        routes.push_back (route);
        midiDepthRoutes.push_back ({ mapping.id, mapping.targetNodeId, mapping.targetParamId, mapping.amount, mapping.unipolar });
    }

    graphModel.setMidiModulationRoutes (std::move (routes));

    // Drop takeover state for removed mappings.
    std::unordered_set<MidiMappingId> liveIds;
    liveIds.reserve (mappings.size());
    for (const auto& mapping : mappings)
        liveIds.insert (mapping.id);

    for (auto it = midiTakeoverState.begin(); it != midiTakeoverState.end();)
        it = liveIds.count (it->first) == 0 ? midiTakeoverState.erase (it) : std::next (it);
}

void ProjectController::persistMidiMappings (const std::vector<MidiMapping>& mappings, bool openUndoStep)
{
    std::vector<ProjectState::PersistedMidiMapping> persisted;
    persisted.reserve (mappings.size());

    for (const auto& mapping : mappings)
    {
        ProjectState::PersistedMidiMapping p;
        p.id = mapping.id;
        p.deviceIdentifier = mapping.deviceIdentifier;
        p.channel = mapping.channel;
        p.messageType = static_cast<int> (mapping.messageType);
        p.number = mapping.number;
        p.targetNodeId = mapping.targetNodeId;
        p.targetParamId = mapping.targetParamId;
        p.targetKind = static_cast<int> (mapping.targetKind);
        p.targetPortId = mapping.targetPortId;
        p.amount = mapping.amount;
        p.unipolar = mapping.unipolar;
        p.takeoverMode = static_cast<int> (mapping.takeoverMode);
        p.relative = mapping.relative;
        p.momentary = mapping.momentary;
        persisted.push_back (p);
    }

    projectState.setMidiMappings (persisted, openUndoStep);
}

std::vector<MidiMapping> ProjectController::loadPersistedMidiMappings() const
{
    std::vector<MidiMapping> mappings;

    for (const auto& p : projectState.getMidiMappings())
    {
        MidiMapping m;
        m.id = p.id;
        m.deviceIdentifier = p.deviceIdentifier;
        m.channel = p.channel;
        m.messageType = static_cast<MidiMappingMessageType> (p.messageType);
        m.number = p.number;
        m.targetNodeId = p.targetNodeId;
        m.targetParamId = p.targetParamId;
        m.targetKind = static_cast<MidiMappingTargetKind> (p.targetKind);
        m.targetPortId = p.targetPortId;
        m.amount = p.amount;
        m.unipolar = p.unipolar;
        m.takeoverMode = static_cast<MidiTakeoverMode> (p.takeoverMode);
        m.relative = p.relative;
        m.momentary = p.momentary;
        mappings.push_back (m);
    }

    return mappings;
}

void ProjectController::setParam (NodeId id, uint32_t paramId, float value)
{
    if (freezeLocksParam (id, paramId))
        return;

    // Drum Kit Reverse and Output need dedicated paths.
    if (const auto* kit = graphModel.getNodeDescriptor (id); kit != nullptr && kit->kind == NodeKind::DrumKit)
    {
        if (const auto decoded = DrumKitProcessor::decodeParamId (paramId))
        {
            if (decoded->local == DrumKitProcessor::reverseLocal)
            {
                (void) setDrumPadReverse (id, decoded->pad, value >= 0.5f);
                return;
            }
            if (decoded->local == DrumKitProcessor::outputLocal)
            {
                (void) setDrumPadOutput (id, decoded->pad, value >= 0.5f);
                return;
            }
        }
    }

    // Drum Synth Type also swaps exposure and ports.
    if (const auto* synth = graphModel.getNodeDescriptor (id);
        synth != nullptr && synth->kind == NodeKind::DrumSynth && paramId == drumsynth::typeParamId)
    {
        (void) setDrumSynthType (id, juce::roundToInt (value));
        return;
    }

    const auto fractionBefore = recordableFractionBefore (id, paramId);   // see previewParam.
    graphModel.setParam (id, paramId, value);
    onManualParamEdit (id, paramId, fractionBefore);

    // Mirror the stored value, not the input.
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    for (const auto& param : desc->params)
    {
        if (param.id != paramId)
            continue;

        projectState.setParam (id, paramId, param.defaultValue);

        // Arm opens take files here, not in setParamValue().
        // Restore loops call that, and must never record.
        // Prepared early for sample accuracy; see RecorderProcessor.h.
        // play() repeats this for restored armed nodes.
        // Disarm finalizes immediately.
        if (desc->kind == NodeKind::Recorder && paramId == RecorderProcessor::armParamId)
        {
            if (param.defaultValue >= 0.5f)
                prepareArmedRecorderTakes();
            else
                finalizeRecorderTakes (id);
        }

        // MidiRecorder: same live-use-only trigger.
        else if (desc->kind == NodeKind::MidiRecorder && paramId == MidiRecorderProcessor::armParamId)
        {
            if (param.defaultValue >= 0.5f)
                prepareArmedMidiRecorderTakes();
            else
                finalizeMidiRecorderTakes (nullptr, id);
        }

        // Piano Roll: disarming merges what was captured right away.
        else if (desc->kind == NodeKind::PianoRoll && paramId == PianoRollProcessor::armParamId)
        {
            if (param.defaultValue < 0.5f)
                finalizePianoRollTakes (nullptr, id);
        }

        // Mixer: same trigger; disarm closes that channel.
        else if (desc->kind == NodeKind::Mixer && paramId > MixerProcessor::recordArmParamBase
                 && paramId <= MixerProcessor::recordArmParamBase + (uint32_t) MixerProcessor::maxInputs)
        {
            if (param.defaultValue >= 0.5f)
                prepareArmedMixerTakes();
            else if (auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id)))
                mixer->finalizeChannelTake ((int) (paramId - MixerProcessor::recordArmParamBase - 1));
        }

        // Section's real side effect needs file I/O here.
        else if (desc->kind == NodeKind::Resampler && paramId == ResamplerPlaybackProcessor::sectionParamId)
        {
            setResamplerSection (id, (int) std::lround (param.defaultValue));
        }

        // Mirrored params update several nodes per call.
        // Persist all in one undo transaction.
        if (param.groupExposedFromNode.has_value())
            persistGroupExposedSourceChain (*param.groupExposedFromNode, *param.groupExposedFromParam);
        else if (param.exposedToGroup)
            persistGroupExposedMirrorChain (id, paramId);

        return;
    }
}

void ProjectController::persistGroupExposedSourceChain (NodeId id, uint32_t paramId)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    for (const auto& param : desc->params)
    {
        if (param.id != paramId)
            continue;

        projectState.setParamNoTransaction (id, paramId, param.defaultValue);

        // Re-exposed mirrors: follow toward the real member.
        if (param.groupExposedFromNode.has_value())
            persistGroupExposedSourceChain (*param.groupExposedFromNode, *param.groupExposedFromParam);

        return;
    }
}

void ProjectController::persistGroupExposedMirrorChain (NodeId id, uint32_t paramId)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    for (const auto& param : desc->params)
    {
        if (param.id != paramId)
            continue;

        if (! param.exposedToGroup)
            return;

        const auto* groupDesc = graphModel.getNodeDescriptor (desc->parentGroupId);
        if (groupDesc == nullptr)
            return;

        for (const auto& mirror : groupDesc->params)
        {
            if (mirror.groupExposedFromNode != id || mirror.groupExposedFromParam != paramId)
                continue;

            projectState.setParamNoTransaction (desc->parentGroupId, mirror.id, mirror.defaultValue);

            // The mirror may be re-exposed higher; keep climbing.
            persistGroupExposedMirrorChain (desc->parentGroupId, mirror.id);
            return;
        }

        return;
    }
}

} // namespace loom
