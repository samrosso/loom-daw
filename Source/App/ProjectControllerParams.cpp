// Parameter edits: setParam/previewParam, exposure to Groups and
// Control targets, modulation edge amounts and MIDI mappings.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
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

    // Mirror only if GraphModel actually had that node/param — same
    // "read back what was really stored" precedent as setParam(), so an
    // unknown id/param can't leave ProjectState recording a flag GraphModel
    // never set.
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
    // If un-exposing a mirror that had ALSO become its own modulation
    // target (a Control edge wired straight onto the Group's own knob, not
    // the source's) — read that state *before* GraphModel's own call below
    // drops it, same "read current state before it changes" ordering
    // setControlTarget's own disable path already uses, and for the same
    // reason: GraphModel::setGroupParamExposed's disable branch now mirrors
    // that same port/edge teardown internally (via setControlTarget), but
    // has no route back into ProjectState (§3.1).
    //
    // Un-exposing also cascades outward (unexposeGroupParamChain): a mirror
    // re-exposed onto an outer Group takes that outer mirror with it, all
    // in one undo step.
    if (! enabled)
    {
        const auto removals = unexposeGroupParamChain (id, paramId);
        if (removals.empty())
            return std::nullopt;

        persistGroupUnexposes (removals, true);
        return removals.back().mirror;   // the innermost: (id, paramId)'s own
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

    // Read before GraphModel drops them: its disable branch tears the
    // mirror's own Control In down internally but has no route back into
    // ProjectState (§3.1).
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

    // Mirror-disconnect any edge wired into the port about to be removed —
    // GraphModel::setControlTarget's disable path does its own
    // disconnect() but has no route back into ProjectState (§3.1: it's
    // deliberately independent of it), so this is the one place that
    // side effect gets mirrored. The edges are noted from GraphModel's
    // current state first, and mirrored only once the call succeeded: a
    // refused disable (a Math, Mod Clips or Noise Sample In fixed port)
    // must leave the tree's edge alone, or undo later loses it.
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

    // Mirror the clamped value GraphModel actually stored, not the raw
    // input — same "read back what was really stored" precedent setParam()
    // already uses.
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

    // Looper node: an action param is a button press, not a value. Fire it,
    // then release it to 0 at once, so a mapping that only sends note-ons
    // fires on every one and the descriptor never rests at 1. Kept out of
    // automation recording, since a press is not a curve.
    if (LooperProcessor::isActionParam (paramId))
        if (const auto* desc = graphModel.getNodeDescriptor (id); desc != nullptr && desc->kind == NodeKind::Looper)
        {
            graphModel.setParam (id, paramId, value);
            graphModel.setParam (id, paramId, 0.0f);
            return;
        }

    // Arrangement automation: a live knob move takes its lane off the
    // arrangement until Stop, or during a record run latches and writes it.
    const auto fractionBefore = recordableFractionBefore (id, paramId);
    graphModel.setParam (id, paramId, value);
    onManualParamEdit (id, paramId, fractionBefore);

    // Resampler node design: the Section param's REAL side effect (decode,
    // publish to the live playback processor, persist the selection) lives in
    // setParam()'s own Resampler branch, which this live-preview path
    // deliberately skips for every other param - a knob drag wants the audio
    // to move without a ProjectState write per tick. Section is the one param
    // where skipping it leaves the control doing nothing at all: MIDI Learn's
    // jump path routes a STEPPED target through here, never through
    // setParam() (see MidiBridge's mappingTriggered callback and
    // GraphModel::setControlTarget's own stepped-target rule), so without
    // this a hardware knob or pad mapped to Section would move a cosmetic
    // number and never switch the take - exactly the use the design spec made
    // it a param for. Gated on the index genuinely changing, so a controller
    // re-sending the same value costs no decode and no undo step.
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
    // M-MIDI.9: one MIDI step's worth of [0, 1] fraction (a CC's own
    // resolution) - used both as "close enough to call it caught up" for
    // pickup mode and as the desync-detection tolerance shared by pickup
    // and scale, since neither should re-arm over noise smaller than the
    // hardware itself is even capable of reporting.
    constexpr float midiTakeoverEpsilon = 1.0f / 127.0f;
}

// M-MIDI.9: resolves the fraction applyMidiMappingValue below should
// actually apply for this message, given `mode` and the mapping's own
// persistent `state` - nullopt means "ignore this message outright"
// (pickup, not yet caught up). A private static method rather than a free
// function (see its own header comment for why - it needs to name the
// private MidiTakeoverState type).
std::optional<float> ProjectController::resolveMidiTakeoverFraction (
    MidiTakeoverMode mode, MidiTakeoverState& state, float currentLiveFraction, float incomingFraction)
{
    // A mismatch between what THIS mapping last wrote and what's actually
    // live now means something else moved the target since - automation,
    // undo, another mapping, a mouse drag. Either mode forgets it was
    // caught up/anchored and has to reconcile again.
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

        // A straight line from the anchor point to (0, 0) or (1, 1),
        // whichever `incomingFraction` is on the far side toward - both
        // hardware and target reach their respective extremes together,
        // with no dead zone from the very first message. anchorRaw sits
        // strictly inside (0, 1) whenever the branch that divides by it
        // is reachable (incomingFraction can't exceed an anchorRaw
        // already at 1, nor go below one already at 0), so neither
        // division needs an extra epsilon guard.
        if (std::fabs (incomingFraction - anchorRaw) < 1.0e-6f)
            resolved = anchorTarget;
        else if (incomingFraction > anchorRaw)
            resolved = anchorTarget + (incomingFraction - anchorRaw) / (1.0f - anchorRaw) * (1.0f - anchorTarget);
        else
            resolved = anchorTarget + (incomingFraction - anchorRaw) / (0.0f - anchorRaw) * (0.0f - anchorTarget);

        return juce::jlimit (0.0f, 1.0f, resolved);
    }

    return incomingFraction;   // jump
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

    // M-MIDI.9/M-MIDI.10: a relative-encoder mapping or a momentary
    // press/release has no absolute physical position to reconcile with
    // the target - `normalizedValue` is already either MidiMappingManager's
    // own accumulated delta position or its forced 1.0/0.0 momentary value,
    // applied directly regardless of takeoverMode. Only a genuinely
    // absolute-position mapping consults takeover state at all.
    if (! mapping.relative && ! mapping.momentary)
    {
        const float rangeSpan = param->range.getEnd() - param->range.getStart();
        const float currentLiveFraction = rangeSpan > 0.0f
            ? juce::jlimit (0.0f, 1.0f, (param->defaultValue - param->range.getStart()) / rangeSpan)
            : 0.0f;

        const auto resolved = resolveMidiTakeoverFraction (
            mapping.takeoverMode, midiTakeoverState[mapping.id], currentLiveFraction, normalizedValue);

        if (! resolved)
            return std::nullopt;   // pickup: hardware hasn't caught up yet - target stays exactly where it is

        fractionToApply = *resolved;
    }

    const float rawValue = param->range.getStart() + fractionToApply * (param->range.getEnd() - param->range.getStart());
    previewParam (mapping.targetNodeId, mapping.targetParamId, rawValue);

    // Mirror the clamped value GraphModel actually stored, not the raw
    // input just computed above - same "read back what was really stored"
    // precedent setParam() follows (see its own comment). Re-fetched fresh
    // rather than reusing `desc`/`param` above - previewParam() mutates
    // GraphModel's own descriptor in place, and the "read back what was
    // really written" contract has always re-fetched after a mutating call
    // here, not trusted a pre-mutation pointer.
    desc = graphModel.getNodeDescriptor (mapping.targetNodeId);
    if (desc == nullptr)
        return std::nullopt;

    for (const auto& p : desc->params)
    {
        if (p.id != mapping.targetParamId)
            continue;

        if (! mapping.relative && ! mapping.momentary)
        {
            // Records what THIS mapping just wrote, regardless of mode -
            // resolveTakeoverFraction's own desync check is what actually
            // consults this, so pickup/scale each get a real starting
            // reference even the first time they're used after the mapping
            // spent a while in jump mode.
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

    // See this method's own header comment for why bipolar remap, not the
    // raw [0, 1] fraction, is what gets stored - matching every other
    // Control source's native published range so ModulationRouter's
    // unipolar/logarithmic math needs zero MIDI-specific special-casing.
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
        // Post-M-MIDI.11 addition: a switchInput-target mapping has no
        // targetParamId at all (targetPortId instead - see MidiMapping's own
        // comment) and is delivered entirely through MidiBridge's
        // mappingTriggered callback calling queueMidiSwitchInput/
        // queueAudioSwitchInput directly, never through ModulationRouter -
        // building a route for one here would just register a bogus
        // (targetParamId == 0) entry no real param ever looks up.
        //
        // Button Macro addition: a buttonMacro-target mapping is the exact
        // same story - targetPortId (the button's Control Out port id)
        // instead of targetParamId, delivered entirely through
        // MidiBridge's mappingTriggered callback calling pressButtonMacroButton
        // directly. See the design spec's "MIDI mapping integration"
        // section for why this bypasses ModulationRouter even though a
        // button's Control Out IS a real Control port elsewhere in the
        // graph (a real Control edge into it still goes through
        // ModulationRouter as normal - only a MIDI-Learn-mapped source
        // takes this direct path, same as a switchInput mapping's own
        // click-equivalent shortcut).
        if (mapping.targetKind == MidiMappingTargetKind::switchInput
            || mapping.targetKind == MidiMappingTargetKind::buttonMacro)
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

    // M-MIDI.9: drops midiTakeoverState for any id no longer in `mappings`
    // - see that member's own comment for why this, not a dedicated
    // removeMapping hook, is where pruning happens.
    std::unordered_set<MidiMappingId> liveIds;
    liveIds.reserve (mappings.size());
    for (const auto& mapping : mappings)
        liveIds.insert (mapping.id);

    for (auto it = midiTakeoverState.begin(); it != midiTakeoverState.end();)
        it = liveIds.count (it->first) == 0 ? midiTakeoverState.erase (it) : std::next (it);
}

void ProjectController::persistMidiMappings (const std::vector<MidiMapping>& mappings)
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

    projectState.setMidiMappings (persisted);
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

    // Drum Kit Reverse and Output have side effects the generic path can't
    // perform (a buffer swap, a port change). A write reaching here (MIDI
    // mapping, a generic knob) takes the dedicated route instead.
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

    const auto fractionBefore = recordableFractionBefore (id, paramId);   // see previewParam
    graphModel.setParam (id, paramId, value);
    onManualParamEdit (id, paramId, fractionBefore);

    // Mirror the clamped value GraphModel actually stored, not the raw
    // input — see the DESIGN NOTE in the header.
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    for (const auto& param : desc->params)
    {
        if (param.id != paramId)
            continue;

        projectState.setParam (id, paramId, param.defaultValue);

        // Recorder: Arm's real side effects (opening/closing a take file)
        // deliberately do NOT live inside RecorderProcessor::
        // setParamValue() — that's also called generically by the
        // project-load/undo/redo restore loop (GraphModel::addLiveNode),
        // which must never itself start writing a file the instant a saved
        // project opens. This is the one deliberate, live-use-only trigger
        // point: a real Arm-on toggle reaching here prepares (opens) a
        // fresh take file right away, regardless of whether transport
        // happens to be playing yet — armAndPrepare() has to run before
        // playback actually starts for the record-start to be genuinely
        // sample-accurate (see RecorderProcessor.h's "writer lifetime
        // hand-off" DESIGN NOTE), and there's no way to know in advance
        // exactly which block Play will land on. play() below repeats this
        // same call for every already-armed node so a node armed via
        // project-load restore (which never reaches this method) still
        // gets prepared before its first live play(). An Arm-off toggle
        // finalizes whatever's in flight immediately, same "don't wait for
        // the next transport stop" reasoning.
        if (desc->kind == NodeKind::Recorder && paramId == RecorderProcessor::armParamId)
        {
            if (param.defaultValue >= 0.5f)
                prepareArmedRecorderTakes();
            else
                finalizeRecorderTakes (id);
        }

        // MidiRecorder: same live-use-only Arm trigger as Recorder above —
        // see MidiRecorderProcessor.h's own "arm lifecycle" DESIGN NOTE.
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

        // Mixer record buttons: same live-use-only trigger as Recorder's Arm
        // above. Disarming closes only that channel's take.
        else if (desc->kind == NodeKind::Mixer && paramId > MixerProcessor::recordArmParamBase
                 && paramId <= MixerProcessor::recordArmParamBase + (uint32_t) MixerProcessor::maxInputs)
        {
            if (param.defaultValue >= 0.5f)
                prepareArmedMixerTakes();
            else if (auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id)))
                mixer->finalizeChannelTake ((int) (paramId - MixerProcessor::recordArmParamBase - 1));
        }

        // Resampler node design: the Section param is display/MIDI-Learn
        // metadata only (see ResamplerPlaybackProcessor's own class
        // comment) - the generic setParam() calls just above already
        // updated its cosmetic defaultValue, but the REAL side effect
        // (decode + publish + update resamplerSelectedSection) needs
        // ProjectController's own file I/O, so it's dispatched here, the
        // same "generic path handles the cosmetic value, a kind-specific
        // branch handles the real side effect" shape the Recorder/
        // MidiRecorder Arm branches just above already establish.
        else if (desc->kind == NodeKind::Resampler && paramId == ResamplerPlaybackProcessor::sectionParamId)
        {
            setResamplerSection (id, (int) std::lround (param.defaultValue));
        }

        // Node grouping: GraphModel::setParam's redirect/forward-sync (see
        // its own comment) can update a SECOND node's descriptor in the
        // same call — and, through a re-exposed mirror, a third, fourth, ...
        // one per nesting level — persist every one of those, in the SAME
        // undo transaction (setParamNoTransaction), so a single knob-drag
        // gesture on any mirror along the chain still costs exactly one
        // undo step and every copy survives a reload in sync. See
        // persistGroupExposedSourceChain/persistGroupExposedMirrorChain's
        // own comment for why this used to stop after one hop.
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

        // A mirror one level further down the chain (a re-exposed inner
        // mirror) has groupExposedFromNode set too — keep following it
        // toward the real member. A real member's own param never has
        // groupExposedFromNode set, so this naturally terminates there.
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

            // The mirror we just persisted can itself be re-exposed one
            // level further up (its own exposedToGroup) — keep climbing.
            persistGroupExposedMirrorChain (desc->parentGroupId, mirror.id);
            return;
        }

        return;
    }
}

} // namespace loom
