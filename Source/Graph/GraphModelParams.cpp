// Parameters and modulation: setParam, exposure to Groups, Control
// targets, edge amounts and the ModulationRouter route rebuild.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/MathProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"

#include <algorithm>
#include <optional>

namespace loom
{
using namespace graphmodel_detail;


void GraphModel::setParam (NodeId id, uint32_t paramId, float value)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    for (auto& param : it->second.params)
    {
        if (param.id != paramId)
            continue;

        // Node grouping: a Group's own params list contains only mirrored
        // copies of an exposed member param (see setGroupParamExposed) —
        // NodeKind::Group has no live processor of its own to push a value
        // into, so redirect the write to the real source instead, then pull
        // the resolved (clamped) value back onto this cosmetic copy so the
        // Group's knob visually agrees with the source it just drove.
        if (param.groupExposedFromNode.has_value())
        {
            setParam (*param.groupExposedFromNode, *param.groupExposedFromParam, value);

            if (const auto sourceIt = descriptors.find (*param.groupExposedFromNode); sourceIt != descriptors.end())
                for (const auto& sourceParam : sourceIt->second.params)
                    if (sourceParam.id == *param.groupExposedFromParam)
                        param.defaultValue = sourceParam.defaultValue;

            return;
        }

        param.defaultValue = juce::jlimit (param.range.getStart(), param.range.getEnd(), value);

        // Envelope's "Log Sustain" toggle isn't a real processor param — it
        // only decides whether the sibling Sustain knob (and any modulation
        // routed onto it) uses the perceptual dB taper. Keep that Sustain
        // param's own ParamDescriptor::logarithmic in step here so a later
        // getGraphState() serialization and the republished mod routes both
        // agree with the toggle. ProjectController::buildDescriptor /
        // ProjectState re-derive the same thing on rebuild/load.
        if (it->second.kind == NodeKind::Envelope && paramId == EnvelopeProcessor::sustainLogParamId)
        {
            const bool on = param.defaultValue >= 0.5f;
            for (auto& sibling : it->second.params)
                if (sibling.id == EnvelopeProcessor::sustainLevelParamId && sibling.logarithmic != on)
                {
                    sibling.logarithmic = on;
                    republishModulationRoutes();
                }
        }

        // A Control source's "Quality" (Low/High) is not a live-processor
        // param at all — it only changes how the router delivers this
        // source's routes (per-sample + de-smooth at High). Re-resolve the
        // route table so forcePerSample / the target's setParamModulated
        // mode pick up the change immediately, the same way the Envelope
        // Log Sustain toggle above does for its own sibling.
        if (paramId == kControlSourceQualityParamId)
            republishModulationRoutes();

        // PluginInstance nodes (in-process or sandboxed) don't implement
        // ParameterizedNode - see this class's header DESIGN NOTE.
        // resolveParamTarget/applyResolvedValue (ModulationRouter.h) are
        // the same dispatch this branch used to inline directly, factored
        // out so ModulationRouter's per-block route-building can share it
        // rather than re-deriving it. Without this, the macro strip's knob
        // (or an LFO's modulation) would move the cached descriptor value
        // only - the live processor/plugin itself would never hear about
        // it.
        if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
            applyResolvedValue (resolveParamTarget (*node->getProcessor(), paramId), param.defaultValue);

        // A latency-deciding param (Limiter's Lookahead, Saturation's
        // Oversampling/OS Filter): re-report the latency and rebuild so
        // latency compensation follows. Only this message-thread path ever
        // writes one (stepped, so never modulated or automated).
        if (const auto& traits = nodeKindTraits (it->second.kind);
            traits.paramAffectsLatency != nullptr && traits.paramAffectsLatency (paramId))
            syncNodeLatency (id);

        // Resampler node design: toGraphNodeId(id) above only ever reaches
        // the CAPTURE half (see ResamplerProcessor.h) - the PLAYBACK half
        // needs the same push, since capture/playback param id ranges are
        // disjoint and each processor's own setParamValue silently ignores
        // an id it doesn't own (see that file's class comment).
        if (it->second.kind == NodeKind::Resampler)
            if (auto* playbackNode = graph.getNodeForId (toResamplerPlaybackGraphNodeId (id)))
                applyResolvedValue (resolveParamTarget (*playbackNode->getProcessor(), paramId), param.defaultValue);

        // Modulation system: keeps ModulationRouter's cached base value in
        // step with the knob's own live position, so a route's per-block
        // "base + modulation" sum reflects an in-progress drag immediately
        // - previewParam() already calls straight through to this method,
        // so no separate hand-off is needed for the base value either.
        //
        // Node grouping: this param's OWN mappedControlPort isn't the only
        // way its base cell can matter - a Group's mirror, one or several
        // levels up through nested exposure, can have its OWN, independent
        // mappedControlPort (setControlTarget called directly on the
        // mirror's param id, minting a Control-In port on the GROUP, not
        // this node - see setGroupParamExposed's own comment on why a
        // mirror always starts un-mapped). republishModulationRoutes always
        // resolves such a route's base cell against THIS real node's own
        // (id, paramId), via resolveModulationTarget - so a write here must
        // refresh that cell whenever the write reaches this node/param,
        // regardless of which knob (this one, or any ancestor mirror) the
        // user actually dragged, not just when this param's own
        // mappedControlPort happens to be set. Walks the mirror chain with
        // its own local (chaseNodeId, chaseParamId) pair, never touching
        // this function's own id/paramId parameters - at each level, looks
        // for a mirror in the current parent Group pointing back at
        // (chaseNodeId, chaseParamId); a level with no such mirror means
        // exposure stops there, so no further ancestor can be exposed
        // either (exposing requires an unbroken chain, one level at a
        // time - see setGroupParamExposed).
        bool anyMirrorIsModulationTarget = false;
        NodeId chaseNodeId = id;
        uint32_t chaseParamId = paramId;
        NodeId chaseGroupId = it->second.parentGroupId;

        while (chaseGroupId != invalidNodeId)
        {
            const auto groupIt = descriptors.find (chaseGroupId);
            if (groupIt == descriptors.end())
                break;

            const ParamDescriptor* mirror = nullptr;
            for (const auto& p : groupIt->second.params)
                if (p.groupExposedFromNode == chaseNodeId && p.groupExposedFromParam == chaseParamId)
                {
                    mirror = &p;
                    break;
                }

            if (mirror == nullptr)
                break;

            if (mirror->mappedControlPort.has_value())
            {
                anyMirrorIsModulationTarget = true;
                break;
            }

            chaseNodeId = chaseGroupId;
            chaseParamId = mirror->id;
            chaseGroupId = groupIt->second.parentGroupId;
        }

        // M-MIDI.5: a MIDI-mapped continuous target has no mappedControlPort
        // at all (it bypasses the port/edge layer entirely - see
        // MidiModulationRoute's own comment), so it needs its OWN check
        // here rather than relying on the mappedControlPort gate above -
        // without this, dragging the knob via the UI (mouse) while a MIDI
        // mapping targets the SAME param would never refresh the base cell,
        // leaving the router summing the MIDI contribution on top of a
        // stale base the instant the user's edit and the mapping's own
        // additive delivery diverge. See isMidiModulationTarget's own
        // comment for why this is a shared method, not a private scan.
        if (param.mappedControlPort.has_value() || anyMirrorIsModulationTarget || isMidiModulationTarget (id, paramId)
            || isAutomationTarget (id, paramId))
            router.getOrCreateBaseValueCell (id, paramId)->store (param.defaultValue, std::memory_order_release);

        // Node grouping: forward-sync into the parent Group's own mirrored
        // copy of THIS param, if the user has exposed it there — keeps the
        // Group's box live when the user drags the original knob inside the
        // group, not just when the mirror itself is dragged.
        if (param.exposedToGroup)
        {
            if (const auto groupIt = descriptors.find (it->second.parentGroupId); groupIt != descriptors.end())
                for (auto& mirror : groupIt->second.params)
                    if (mirror.groupExposedFromNode == id && mirror.groupExposedFromParam == paramId)
                        mirror.defaultValue = param.defaultValue;
        }

        return;
    }
}

void GraphModel::setParamExposed (NodeId id, uint32_t paramId, bool exposed)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    for (auto& param : it->second.params)
    {
        if (param.id == paramId)
        {
            param.exposed = exposed;
            return;
        }
    }
}

std::optional<ParamDescriptor> GraphModel::setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
    {
        juce::Logger::writeToLog ("GraphModel::setGroupParamExposed: unknown node " + juce::String (id));
        return std::nullopt;
    }

    auto& memberDesc = it->second;
    ParamDescriptor* param = nullptr;
    for (auto& p : memberDesc.params)
        if (p.id == paramId) { param = &p; break; }

    if (param == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::setGroupParamExposed: unknown param " + juce::String (paramId)
                                  + " on node " + juce::String (id));
        return std::nullopt;
    }

    if (param->exposedToGroup == enabled)
    {
        juce::Logger::writeToLog ("GraphModel::setGroupParamExposed: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " already "
                                  + juce::String (enabled ? "exposed" : "un-exposed"));
        return std::nullopt;
    }

    const auto groupIt = descriptors.find (memberDesc.parentGroupId);
    if (groupIt == descriptors.end() || groupIt->second.kind != NodeKind::Group)
    {
        juce::Logger::writeToLog ("GraphModel::setGroupParamExposed: rejected - node " + juce::String (id)
                                  + " has no parent Group to expose onto");
        return std::nullopt;
    }

    auto& groupParams = groupIt->second.params;

    if (enabled)
    {
        uint32_t nextParamId = 1;
        for (const auto& p : groupParams)
            nextParamId = juce::jmax (nextParamId, p.id + 1);

        ParamDescriptor mirror = *param;    // copies name/range/defaultValue/resetValue/stepped
        mirror.id = nextParamId;
        mirror.exposedToGroup = false;              // meaningless on the mirror itself

        // Always starts un-mapped even if the real source already has its
        // own mappedControlPort set - the two are independent surfaces with
        // independent Control-In ports (the source's own port lives on the
        // source node; a mirror that's ALSO wanted as a modulation target
        // needs its own separate port minted on the Group itself, via a
        // later setControlTarget(groupId, mirror.id, true) call - the same
        // "mod" button on the mirror's own knob). See setParam's Group-
        // redirect branch and setControlTarget's own contract for how a
        // Control edge landing on the mirror's port then resolves through
        // to the real source - resolveModulationTarget.
        mirror.mappedControlPort.reset();
        mirror.groupExposedFromNode = id;
        mirror.groupExposedFromParam = paramId;

        groupParams.push_back (mirror);
        param->exposedToGroup = true;
        return mirror;
    }

    for (auto mIt = groupParams.begin(); mIt != groupParams.end(); ++mIt)
    {
        if (mIt->groupExposedFromNode == id && mIt->groupExposedFromParam == paramId)
        {
            // If the mirror itself became a modulation target (its own
            // "mod" button, separate from the source's), drop that Control-
            // In port - and whatever edge was wired into it - first, via
            // the exact same path a direct un-mod click would use, so
            // un-exposing never leaves a dangling port/edge pointing at a
            // param that's about to disappear from groupParams entirely.
            if (mIt->mappedControlPort.has_value())
                (void) setControlTarget (groupIt->second.id, mIt->id, false);

            ParamDescriptor removed = *mIt;
            groupParams.erase (mIt);
            param->exposedToGroup = false;
            return removed;
        }
    }

    // exposedToGroup was true but no matching mirror was found - shouldn't
    // happen (the two are always set together), but fail safe rather than
    // silently leaving a dangling flag with nothing to report back.
    juce::Logger::writeToLog ("GraphModel::setGroupParamExposed: exposedToGroup was set but no mirror was found for param "
                              + juce::String (paramId) + " on node " + juce::String (id));
    return std::nullopt;
}

std::optional<PortDescriptor> GraphModel::setControlTarget (NodeId id, uint32_t paramId, bool enabled)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: unknown node " + juce::String (id));
        return std::nullopt;
    }

    auto& desc = it->second;
    ParamDescriptor* param = nullptr;
    for (auto& p : desc.params)
    {
        if (p.id == paramId)
        {
            param = &p;
            break;
        }
    }

    if (param == nullptr)
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: unknown param " + juce::String (paramId)
                                  + " on node " + juce::String (id));
        return std::nullopt;
    }

    if (enabled)
    {
        if (param->stepped)
        {
            juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                      + " on node " + juce::String (id) + " is a stepped/discrete choice, not a "
                                      "valid modulation target (continuously modulating one is DSP-unstable)");
            return std::nullopt;
        }

        if (param->mappedControlPort.has_value())
        {
            juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                      + " on node " + juce::String (id) + " is already a modulation target");
            return std::nullopt;
        }

        PortId maxPortId = 0;
        for (const auto& p : desc.ports)
            maxPortId = juce::jmax (maxPortId, p.id);

        // A Drum Kit reserves ids 100..115 for pad ports that appear later,
        // so a minted Control In never takes one of them.
        if (desc.kind == NodeKind::DrumKit)
            maxPortId = juce::jmax (maxPortId, DrumKitProcessor::padPortId (DrumKitProcessor::numPads - 1));

        const PortDescriptor newPort { maxPortId + 1, param->name + " Mod", PortKind::Control, PortDirection::In, 0 };
        desc.ports.push_back (newPort);
        param->mappedControlPort = newPort.id;

        // Seeds the base cell immediately so a route built against this
        // port (once a Control edge is wired into it) sums against the
        // param's actual current value from the first block, not 0.
        router.getOrCreateBaseValueCell (id, paramId)->store (param->defaultValue, std::memory_order_release);
        republishModulationRoutes();

        return newPort;
    }

    if (! param->mappedControlPort.has_value())
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is not currently a modulation target");
        return std::nullopt;
    }

    // A Math node's inputs ARE its Control In ports (MathProcessor.h);
    // removing one goes through removeMathInput, never this toggle.
    if (desc.kind == NodeKind::Math && MathProcessor::isInputParamId (paramId))
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is a Math input, its port is fixed");
        return std::nullopt;
    }

    // Same for a Mod Clips input (AudioSwitchProcessor.h): removing one goes
    // through removeAudioSwitchInput.
    if (desc.kind == NodeKind::ModSwitch && AudioSwitchProcessor::isInputParamId (paramId))
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is a Mod Clips input, its port is fixed");
        return std::nullopt;
    }

    // Same for a Noise node's Sample In (NoiseModulatorProcessor.h).
    if (desc.kind == NodeKind::NoiseModulator && paramId == NoiseModulatorProcessor::sampleInParamId)
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is Sample In, its port is fixed");
        return std::nullopt;
    }

    const PortId portId = *param->mappedControlPort;

    // Drop any edge already wired into the port being removed, via the
    // exact same disconnect() a user-initiated disconnect uses (a no-op on
    // the live graph for a Control edge, which was never wired into
    // AudioProcessorGraph to begin with - see wireLiveConnection).
    std::vector<EdgeId> toDisconnect;
    for (const auto& [edgeId, edge] : edges)
        if (edge.toNode == id && edge.toPort == portId)
            toDisconnect.push_back (edgeId);

    for (const auto edgeId : toDisconnect)
        disconnect (edgeId);

    PortDescriptor removedPort;
    for (auto portIt = desc.ports.begin(); portIt != desc.ports.end(); ++portIt)
    {
        if (portIt->id == portId)
        {
            removedPort = *portIt;
            desc.ports.erase (portIt);
            break;
        }
    }

    param->mappedControlPort = std::nullopt;
    republishModulationRoutes();

    return removedPort;
}

void GraphModel::setEdgeAmount (EdgeId id, float amount)
{
    const auto it = edges.find (id);
    if (it == edges.end())
        return;

    const auto* fromDesc = getNodeDescriptor (it->second.fromNode);
    const auto* fromPort = fromDesc != nullptr ? findPort (*fromDesc, it->second.fromPort, PortDirection::Out)
                                                : nullptr;
    if (fromPort == nullptr || fromPort->kind != PortKind::Control)
        return;

    it->second.amount = juce::jlimit (-1.0f, 1.0f, amount);
    republishModulationRoutes();
}

void GraphModel::previewEdgeAmount (EdgeId id, float amount)
{
    const auto it = edges.find (id);
    if (it == edges.end())
        return;

    const auto* fromDesc = getNodeDescriptor (it->second.fromNode);
    const auto* fromPort = fromDesc != nullptr ? findPort (*fromDesc, it->second.fromPort, PortDirection::Out)
                                                : nullptr;
    if (fromPort == nullptr || fromPort->kind != PortKind::Control)
        return;

    const auto clamped = juce::jlimit (-1.0f, 1.0f, amount);
    it->second.amount = clamped;
    router.getOrCreateEdgeAmountCell (id)->store (clamped, std::memory_order_release);
}

void GraphModel::setEdgeUnipolar (EdgeId id, bool unipolar)
{
    const auto it = edges.find (id);
    if (it == edges.end())
        return;

    const auto* fromDesc = getNodeDescriptor (it->second.fromNode);
    const auto* fromPort = fromDesc != nullptr ? findPort (*fromDesc, it->second.fromPort, PortDirection::Out)
                                                : nullptr;
    if (fromPort == nullptr || fromPort->kind != PortKind::Control)
        return;

    it->second.unipolar = unipolar;
    republishModulationRoutes();
}

void GraphModel::collectModulationSources (NodeId nodeId, PortId fromPort,
                                           std::vector<ResolvedModulationSource>& out,
                                           std::vector<NodeId>& visiting) const
{
    const auto it = descriptors.find (nodeId);
    if (it == descriptors.end())
        return;

    const auto& desc = it->second;

    if (desc.kind == NodeKind::TunnelOut)
    {
        if (std::find (visiting.begin(), visiting.end(), nodeId) != visiting.end())
            return;   // tunnels feeding each other in a loop: nothing real at the end

        if (tunnelKindOf (desc) != PortKind::Control || desc.tunnelChannel.isEmpty())
            return;

        visiting.push_back (nodeId);
        const auto inPort = tunnelPortIdForKind (PortKind::Control);

        for (const auto& [inId, inDesc] : descriptors)
        {
            if (inDesc.kind != NodeKind::TunnelIn || inDesc.tunnelChannel != desc.tunnelChannel
                || tunnelKindOf (inDesc) != PortKind::Control)
                continue;

            for (const auto& [edgeId, edge] : edges)
                if (edge.toNode == inId && edge.toPort == inPort)
                    collectModulationSources (edge.fromNode, edge.fromPort, out, visiting);
        }

        visiting.pop_back();
        return;
    }

    if (desc.kind == NodeKind::Group)
    {
        // Same chase as resolveModulationSource's Group case, recursing here
        // so a Tunnel Out inside the group still expands.
        for (const auto& [childId, childDesc] : descriptors)
        {
            if (childDesc.parentGroupId != nodeId || childDesc.kind != NodeKind::GroupOutput)
                continue;

            const bool hasMatchingPort = std::any_of (childDesc.ports.begin(), childDesc.ports.end(),
                                                       [fromPort] (const PortDescriptor& p)
                                                       { return p.id == fromPort && p.direction == PortDirection::In; });
            if (! hasMatchingPort)
                return;

            for (const auto& [edgeId, innerEdge] : edges)
                if (innerEdge.toNode == childId && innerEdge.toPort == fromPort)
                {
                    collectModulationSources (innerEdge.fromNode, innerEdge.fromPort, out, visiting);
                    return;
                }

            return;
        }

        return;
    }

    out.push_back ({ nodeId, fromPort });
}

void GraphModel::setMidiModulationRoutes (std::vector<MidiModulationRoute> routes)
{
    midiModulationRoutes = std::move (routes);
    republishModulationRoutes();
}

bool GraphModel::isMidiModulationTarget (NodeId nodeId, uint32_t paramId) const
{
    // Linear scan is fine here - the same "cheap enough not to bother with
    // a map" precedent every other small, hand-authored-session-sized list
    // in this class already relies on (e.g. edges/midiModulationRoutes
    // themselves).
    return std::any_of (midiModulationRoutes.begin(), midiModulationRoutes.end(),
        [nodeId, paramId] (const MidiModulationRoute& r) { return r.targetNodeId == nodeId && r.targetParamId == paramId; });
}

void GraphModel::setAutomationRoutes (std::vector<AutomationRouteSpec> routes)
{
    // A param that loses its lane must go back to its knob value, but the
    // audio thread may still render one block from the previous snapshot.
    // So each dropped target stays one more round as an inert, detached
    // route: deliverBlock() writes its knob value once it sees it, then
    // skips it (the unchanged-value gate). Cleared on the next call.
    releasedAutomationTargets.clear();
    for (const auto& old : automationRoutes)
    {
        const bool kept = std::any_of (routes.begin(), routes.end(), [&old] (const AutomationRouteSpec& r)
                                       { return r.targetNodeId == old.targetNodeId && r.targetParamId == old.targetParamId; });
        if (! kept)
            releasedAutomationTargets.push_back ({ old.targetNodeId, old.targetParamId, false, nullptr });
    }

    automationRoutes = std::move (routes);
    republishModulationRoutes();
}

bool GraphModel::isAutomationTarget (NodeId nodeId, uint32_t paramId) const
{
    return std::any_of (automationRoutes.begin(), automationRoutes.end(),
        [nodeId, paramId] (const AutomationRouteSpec& r) { return r.targetNodeId == nodeId && r.targetParamId == paramId; });
}

void GraphModel::republishModulationRoutes()
{
    ModulationSnapshot snapshot;

    // Every node a route below touches, for phased rendering (see
    // refreshSubBlockFamilies). Keys are plain graph uids: a node's own
    // NodeId, which is also its helpers' family key.
    std::unordered_set<std::uint32_t> subBlockNodes;
    const auto markSubBlock = [&subBlockNodes] (NodeId id) { subBlockNodes.insert (toGraphNodeId (id).uid); };

    // Freshly resolved (nodeId, paramId) -> quality-mode set, diffed against
    // `modulatedParams` after publish() so each affected native target is
    // told how it is now modulated - see this method's tail and
    // ParameterizedNode::setParamModulated.
    std::map<std::pair<NodeId, uint32_t>, int> newModulated;

    // A Control SOURCE's own "Quality" stepped param (Low/High) decides
    // whether routes fed by it get per-sample delivery + full de-smoothing
    // (High, mode 2) or the router's existing auto behaviour + 10 ms
    // smoothing (Low, mode 1). Absent (source has no Quality param yet, or a
    // MIDI mapping) => Low.
    const auto sourceQualityMode = [] (const NodeDescriptor* sd) -> int
    {
        if (sd != nullptr)
            for (const auto& p : sd->params)
                if (p.id == kControlSourceQualityParamId)
                    return p.defaultValue >= 0.5f ? 2 : 1;
        return 1;
    };

    const auto recordModulated = [&newModulated] (NodeId nodeId, uint32_t paramId, int mode)
    {
        const std::pair<NodeId, uint32_t> key { nodeId, paramId };
        const auto it = newModulated.find (key);
        newModulated[key] = it == newModulated.end() ? mode : juce::jmax (it->second, mode);
    };

    for (const auto& [edgeId, edge] : edges)
    {
        if (snapshot.count >= ModulationSnapshot::maxRoutes)
        {
            juce::Logger::writeToLog ("GraphModel::republishModulationRoutes: dropped edge " + juce::String (edgeId)
                                      + " - ModulationSnapshot::maxRoutes exceeded");
            break;
        }

        const auto* fromDesc = getNodeDescriptor (edge.fromNode);
        const auto* toDesc = getNodeDescriptor (edge.toNode);
        if (fromDesc == nullptr || toDesc == nullptr)
            continue;

        const auto* fromPort = findPort (*fromDesc, edge.fromPort, PortDirection::Out);
        if (fromPort == nullptr || fromPort->kind != PortKind::Control)
            continue;

        // Node grouping: the edge's literal endpoints may themselves be a
        // Group's own mirrored surfaces (an exposed-param mirror on the
        // target side, or a Control-kind GroupInput/GroupOutput boundary
        // port on either side) rather than a real node/param/port with its
        // own live processor — chase both through to whatever's real before
        // doing anything else. A plain, non-Group edge resolves to itself
        // trivially (resolveModulationTarget/Source's own fallback), so
        // this costs nothing for the common case.
        // Tunnel: a Control Tunnel Out stands for every source feeding its
        // channel's Tunnel Ins, so one edge out of it can mean several
        // routes, one per real source, all at this edge's own depth. Every
        // other edge resolves to at most one source, as it always did. An
        // empty list is a boundary port or tunnel with nothing on its other
        // side yet.
        std::vector<ResolvedModulationSource> resolvedSources;
        std::vector<NodeId> visitingTunnels;
        collectModulationSources (edge.fromNode, edge.fromPort, resolvedSources, visitingTunnels);
        if (resolvedSources.empty())
            continue;

        const auto resolvedTarget = resolveModulationTarget (edge.toNode, edge.toPort);
        if (! resolvedTarget.has_value())
            continue;   // a mirror/boundary port with nothing real behind it yet

        const auto* resolvedToDesc = getNodeDescriptor (resolvedTarget->nodeId);
        if (resolvedToDesc == nullptr)
            continue;

        // Which param does this Control edge modulate? Cross-referenced by
        // walking the RESOLVED target's params for the one whose id matches
        // - not by mappedControlPort here, since the resolved node's own
        // param may be reached via a Group-boundary port rather than its
        // own mappedControlPort (that field only ever names a port on the
        // node the caller wired the edge onto directly, i.e. edge.toNode,
        // which for a boundary-port route is the Group, not this resolved
        // node).
        const ParamDescriptor* targetParam = nullptr;
        for (const auto& p : resolvedToDesc->params)
        {
            if (p.id == resolvedTarget->paramId)
            {
                targetParam = &p;
                break;
            }
        }

        if (targetParam == nullptr)
            continue;

        auto targetNode = graph.getNodeForId (toGraphNodeId (resolvedTarget->nodeId));
        if (targetNode == nullptr)
            continue;   // no live processor to drive

        bool firstSourceOfEdge = true;

        for (const auto& resolvedSource : resolvedSources)
        {
            if (snapshot.count >= ModulationSnapshot::maxRoutes)
            {
                juce::Logger::writeToLog ("GraphModel::republishModulationRoutes: dropped a tunnel source of edge "
                                          + juce::String (edgeId) + " - ModulationSnapshot::maxRoutes exceeded");
                break;
            }

            const auto* sourceDesc = getNodeDescriptor (resolvedSource.nodeId);
            const auto* sourcePort = sourceDesc != nullptr
                                        ? findPort (*sourceDesc, resolvedSource.portId, PortDirection::Out)
                                        : nullptr;
            if (sourcePort == nullptr || sourcePort->kind != PortKind::Control)
                continue;

            ModulationRoute route;
            route.targetNode = targetNode;   // keeps the target's processor alive - see ModulationRouter's class comment
            route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);
            route.sourceValue = router.getOrCreateSourceValueCell (resolvedSource.nodeId, sourcePort->id);
            route.baseValue = router.getOrCreateBaseValueCell (resolvedTarget->nodeId, targetParam->id);

            // Reseed the base cell from the resolved target param's own
            // authoritative current value on every republish - the same thing
            // the MIDI-mapping branch below already does, for the same reason.
            // setControlTarget seeds this cell once, when it mints the
            // Control-In port, and setParam keeps it in step with a live knob
            // drag - but a Control-edge route can also be (re)built for a target
            // that never saw either call on its own (nodeId, paramId):
            // duplicateNodes() copies a param descriptor that ALREADY carries
            // mappedControlPort and reconnects the Control edge between the
            // copies, and a fresh-process project load restores the same shape.
            // Both leave getOrCreateBaseValueCell() handing back a never-written
            // 0, so the router summed the modulation on top of 0 and the copy's
            // knob collapsed to the bottom of its range. targetParam->defaultValue
            // is exactly what setParam keeps in sync regardless of which path
            // (UI drag, MIDI, another route) last touched it, so this is always
            // correct; republished only on a structural change, never per block,
            // so it is cheap.
            route.baseValue->store (targetParam->defaultValue, std::memory_order_release);

            route.liveValue = router.getOrCreateLiveValueCell (resolvedTarget->nodeId, targetParam->id);
            route.amount = edge.amount;
            route.amountCell = router.getOrCreateEdgeAmountCell (edgeId);
            route.amountCell->store (edge.amount, std::memory_order_release);

            // The edge's glow reads one cell, so only the first source of a
            // summed tunnel writes it rather than each overwriting the last.
            if (firstSourceOfEdge)
                route.contributionCell = router.getOrCreateEdgeContributionCell (edgeId);
            firstSourceOfEdge = false;

            route.targetRange = targetParam->range;
            route.logarithmic = targetParam->logarithmic;
            route.unipolar = edge.unipolar;
            route.sourceRange = { sourcePort->controlRangeMin, sourcePort->controlRangeMax };

            const int qualityMode = sourceQualityMode (sourceDesc);
            route.forcePerSample = (qualityMode == 2);
            if (route.target.nativeTarget != nullptr)
                recordModulated (resolvedTarget->nodeId, targetParam->id, qualityMode);

            markSubBlock (resolvedTarget->nodeId);
            markSubBlock (resolvedSource.nodeId);
            snapshot.routes[(size_t) snapshot.count++] = std::move (route);
        }
    }

    // M-MIDI.5: fold in every MIDI Learn mapping's own route, exactly the
    // same shape the edge loop above builds, minus the source-port/Group-
    // boundary resolution steps (a mapping already directly names its
    // target, no port or mirror chasing needed - see MidiModulationRoute's
    // own comment). Silently skipped: an unknown target node/param (the
    // mapping outlived a removed node - same "just don't corrupt state"
    // contract every other silent-skip in this method already has) and a
    // STEPPED target (continuously modulating a discrete choice is
    // DSP-unstable - the exact rule setControlTarget already enforces for
    // a real Control edge; ProjectController::syncMidiModulationRoutes
    // never hands one of these in, but this is still checked here as the
    // authoritative gate, not merely trusted from the caller).
    for (const auto& midiRoute : midiModulationRoutes)
    {
        if (snapshot.count >= ModulationSnapshot::maxRoutes)
        {
            juce::Logger::writeToLog ("GraphModel::republishModulationRoutes: dropped MIDI mapping "
                                      + juce::String (midiRoute.mappingId) + " - ModulationSnapshot::maxRoutes exceeded");
            break;
        }

        const auto* targetDesc = getNodeDescriptor (midiRoute.targetNodeId);
        if (targetDesc == nullptr)
            continue;

        const ParamDescriptor* targetParam = nullptr;
        for (const auto& p : targetDesc->params)
        {
            if (p.id == midiRoute.targetParamId)
            {
                targetParam = &p;
                break;
            }
        }

        if (targetParam == nullptr || targetParam->stepped)
            continue;

        auto targetNode = graph.getNodeForId (toGraphNodeId (midiRoute.targetNodeId));
        if (targetNode == nullptr)
            continue;   // no live processor to drive

        ModulationRoute route;
        route.targetNode = targetNode;
        route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);

        auto* midiBlock = router.getOrCreateMidiSourceValueBlock (midiRoute.mappingId);
        route.sourceValue = midiBlock;
        route.midiSourceValueBlockForRefresh = midiBlock;
        route.midiHeldValue = router.getOrCreateMidiHeldValueCell (midiRoute.mappingId);

        route.baseValue = router.getOrCreateBaseValueCell (midiRoute.targetNodeId, targetParam->id);

        // Reseed here, every republish, from this descriptor's own
        // authoritative current value - identical to the Control-edge branch
        // above and for the same reason: cheap (a handful of mappings,
        // republished only on a capture/amount/unipolar edit, not per block)
        // and always correct, since targetParam->defaultValue is exactly
        // what setParam already keeps in sync regardless of which path (UI
        // drag, MIDI jump-mode, another route) last touched it. A MIDI
        // mapping in particular has no port-creation moment at all (it names
        // its target directly, no setControlTarget call), so without this a
        // target with no prior real Control edge would silently start its
        // MIDI route summing against a never-written 0 instead of its real
        // value.
        route.baseValue->store (targetParam->defaultValue, std::memory_order_release);

        route.liveValue = router.getOrCreateLiveValueCell (midiRoute.targetNodeId, targetParam->id);
        route.amount = midiRoute.amount;
        route.targetRange = targetParam->range;
        route.logarithmic = targetParam->logarithmic;
        route.unipolar = midiRoute.unipolar;

        // A MIDI Learn mapping has no source node / Quality param — always
        // Low (10 ms smoothing, no forced per-sample delivery).
        if (route.target.nativeTarget != nullptr)
            recordModulated (midiRoute.targetNodeId, targetParam->id, 1);
        // sourceRange left at ModulationRoute's own default [-1, 1] -
        // MidiMappingManager's incoming value is already normalized to a
        // plain [0, 1] fraction of the triggering message's own range;
        // ProjectController::updateMidiMappingSourceValue remaps that to
        // bipolar [-1, 1] (2*fraction - 1) before storing it, matching
        // every other Control source's native published range exactly -
        // see that method's own comment.

        markSubBlock (midiRoute.targetNodeId);
        snapshot.routes[(size_t) snapshot.count++] = std::move (route);
    }

    // Arrangement automation, then the inert routes of targets that just
    // lost their lane (see setAutomationRoutes). Same target resolution as
    // the MIDI branch above: the spec names its param directly.
    static const auto emptyCurve = std::make_shared<const AutomationCurve>();
    const auto addAutomation = [&] (const AutomationRouteSpec& spec)
    {
        if (snapshot.automationCount >= ModulationSnapshot::maxAutomations)
        {
            juce::Logger::writeToLog ("GraphModel::republishModulationRoutes: dropped an automation lane - "
                                      "ModulationSnapshot::maxAutomations exceeded");
            return;
        }

        const auto* targetDesc = getNodeDescriptor (spec.targetNodeId);
        if (targetDesc == nullptr)
            return;

        const ParamDescriptor* targetParam = nullptr;
        for (const auto& p : targetDesc->params)
            if (p.id == spec.targetParamId)
            {
                targetParam = &p;
                break;
            }

        if (targetParam == nullptr || targetParam->stepped)
            return;

        auto targetNode = graph.getNodeForId (toGraphNodeId (spec.targetNodeId));
        if (targetNode == nullptr)
            return;

        AutomationRoute route;
        route.targetNode = targetNode;
        route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);
        route.baseValue = router.getOrCreateBaseValueCell (spec.targetNodeId, targetParam->id);
        route.baseValue->store (targetParam->defaultValue, std::memory_order_release);   // same reseed as above
        route.liveValue = router.getOrCreateLiveValueCell (spec.targetNodeId, targetParam->id);
        route.targetRange = targetParam->range;
        route.logarithmic = targetParam->logarithmic;
        route.attached = spec.attached && spec.curve != nullptr;
        route.curve = spec.curve != nullptr ? spec.curve : emptyCurve;

        // Smoothed at Low quality: a curve is slow, and the 10 ms ramp
        // softens the step where a clip starts or ends. A High source on
        // the same param still wins via recordModulated's max.
        if (route.target.nativeTarget != nullptr && spec.curve != nullptr)
            recordModulated (spec.targetNodeId, targetParam->id, 1);

        markSubBlock (spec.targetNodeId);
        snapshot.automations[(size_t) snapshot.automationCount++] = std::move (route);
    };

    for (const auto& spec : automationRoutes)
        addAutomation (spec);
    for (const auto& spec : releasedAutomationTargets)
        addAutomation (spec);

    // Before publishing, so a new target's plan is in place no later than
    // its route. Either order leaves at most one callback where they
    // disagree; a coarse target then holds the ramp's last value for the
    // rest of that segment (ModulatableParam::pushRamp).
    routeSubBlockNodes = std::move (subBlockNodes);
    refreshSubBlockFamilies();

    router.publish (std::move (snapshot));

    // Diff the resolved modulated-param set against the previous publish and
    // notify each affected native target. Message-thread only, same as the
    // rest of this method. A node that has since been removed (clear(),
    // removeNode()) simply resolves to null here and is skipped - it has no
    // smoothing left to restore.
    const auto notify = [this] (NodeId nodeId, uint32_t paramId, int mode)
    {
        if (auto* pn = dynamic_cast<ParameterizedNode*> (getLiveProcessor (nodeId)))
            pn->setParamModulated (paramId, mode);
    };

    for (const auto& [key, mode] : newModulated)
    {
        const auto prev = modulatedParams.find (key);
        if (prev == modulatedParams.end() || prev->second != mode)
            notify (key.first, key.second, mode);
    }

    for (const auto& [key, mode] : modulatedParams)
    {
        juce::ignoreUnused (mode);
        if (newModulated.find (key) == newModulated.end())
            notify (key.first, key.second, 0);
    }

    modulatedParams = std::move (newModulated);
}

} // namespace loom
