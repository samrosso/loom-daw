// Parameters, Group exposure, Control targets and modulation routes.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/MathProcessor.h"
#include "../Nodes/MixerProcessor.h"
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

        // Group params are mirrors: redirect to the source.
        // Then copy the clamped value back.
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

        // Log Sustain isn't a processor param.
        // It sets Sustain's taper; keep that flag synced.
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

        // Quality only changes how routes deliver. Republish.
        if (paramId == kControlSourceQualityParamId)
            republishModulationRoutes();

        // Plugins aren't ParameterizedNode, so dispatch differs.
        // Otherwise only the cached value would move.
        if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
            applyResolvedValue (resolveParamTarget (*node->getProcessor(), paramId), param.defaultValue);

        // Latency params: re-report and rebuild for compensation.
        // Under a lane the reserve holds; nothing moves.
        if (const auto& traits = nodeKindTraits (it->second.kind);
            traits.paramAffectsLatency != nullptr && traits.paramAffectsLatency (paramId))
            syncNodeLatency (id);

        // Resampler's playback half needs the same push.
        // Each half ignores ids it doesn't own.
        if (it->second.kind == NodeKind::Resampler)
            if (auto* playbackNode = graph.getNodeForId (toResamplerPlaybackGraphNodeId (id)))
                applyResolvedValue (resolveParamTarget (*playbackNode->getProcessor(), paramId), param.defaultValue);

        // Keep the router's base value in step.
        //
        // Ancestor Group mirrors may be modulation targets.
        // Their routes read this node's base cell.
        // So walk the mirror chain using local ids.
        // A level without a mirror ends the chain.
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

        // MIDI-mapped targets have no mappedControlPort; check separately.
        // Else the router sums on a stale base.
        if (param.mappedControlPort.has_value() || anyMirrorIsModulationTarget || isMidiModulationTarget (id, paramId)
            || isAutomationTarget (id, paramId))
            router.getOrCreateBaseValueCell (id, paramId)->store (param.defaultValue, std::memory_order_release);

        // Keep the parent Group's mirror knob live.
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

        ParamDescriptor mirror = *param;    // copies name/range/defaultValue/resetValue/stepped.
        mirror.id = nextParamId;
        mirror.exposedToGroup = false;              // meaningless on the mirror itself.

        // Mirrors start unmapped. Modulating one needs
        // setControlTarget on the mirror's own id.
        // resolveModulationTarget follows it to the source.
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
            // Un-mod the mirror first, leaving nothing dangling.
            if (mIt->mappedControlPort.has_value())
                (void) setControlTarget (groupIt->second.id, mIt->id, false);

            ParamDescriptor removed = *mIt;
            groupParams.erase (mIt);
            param->exposedToGroup = false;
            return removed;
        }
    }

    // Flag without mirror shouldn't happen. Fail safe.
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
        if (param->stepped && ! param->quantized)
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

        // DrumKit reserves ids 100..115 for pad ports.
        if (desc.kind == NodeKind::DrumKit)
            maxPortId = juce::jmax (maxPortId, DrumKitProcessor::padPortId (DrumKitProcessor::numPads - 1));

        // Mixer reserves low odd ids for inputs.
        if (desc.kind == NodeKind::Mixer)
            maxPortId = juce::jmax (maxPortId, (PortId) (2 * MixerProcessor::maxInputs - 1));

        const PortDescriptor newPort { maxPortId + 1, param->name + " Mod", PortKind::Control, PortDirection::In, 0 };
        desc.ports.push_back (newPort);
        param->mappedControlPort = newPort.id;

        // Seed the base cell with the current value.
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

    // Math inputs are removed via removeMathInput only.
    if (desc.kind == NodeKind::Math && MathProcessor::isInputParamId (paramId))
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is a Math input, its port is fixed");
        return std::nullopt;
    }

    // Mod Clips inputs go through removeAudioSwitchInput.
    if (desc.kind == NodeKind::ModSwitch && AudioSwitchProcessor::isInputParamId (paramId))
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is a Mod Clips input, its port is fixed");
        return std::nullopt;
    }

    // Same for a Noise node's Sample In.
    if (desc.kind == NodeKind::NoiseModulator && paramId == NoiseModulatorProcessor::sampleInParamId)
    {
        juce::Logger::writeToLog ("GraphModel::setControlTarget: rejected - param " + juce::String (paramId)
                                  + " on node " + juce::String (id) + " is Sample In, its port is fixed");
        return std::nullopt;
    }

    const PortId portId = *param->mappedControlPort;

    // Disconnect the port's edges like a user disconnect.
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
            return;   // tunnel loop with nothing real at the end.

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
        // As resolveModulationSource's Group case, recursing for tunnels.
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
    midiTargetKeys.clear();
    for (const auto& r : midiModulationRoutes)
    {
        midiTargetKeys.emplace (r.targetNodeId, r.targetParamId);
        const auto resolved = resolveModulationTargetParam (r.targetNodeId, r.targetParamId);
        midiTargetKeys.emplace (resolved.nodeId, resolved.paramId);
    }
    republishModulationRoutes();
}

bool GraphModel::isMidiModulationTarget (NodeId nodeId, uint32_t paramId) const
{
    return midiTargetKeys.count ({ nodeId, paramId }) != 0;
}

void GraphModel::setAutomationRoutes (std::vector<AutomationRouteSpec> routes)
{
    // The audio thread may still use the old snapshot.
    // Dropped targets get one inert route restoring knob values.
    // Cleared on the next call.
    releasedAutomationTargets.clear();
    for (const auto& old : automationRoutes)
    {
        const bool kept = std::any_of (routes.begin(), routes.end(), [&old] (const AutomationRouteSpec& r)
                                       { return r.targetNodeId == old.targetNodeId && r.targetParamId == old.targetParamId; });
        if (! kept)
            releasedAutomationTargets.push_back ({ old.targetNodeId, old.targetParamId, false, nullptr });
    }

    std::set<NodeId> touched;
    for (const auto& r : automationRoutes)
        touched.insert (r.targetNodeId);
    for (const auto& r : routes)
        touched.insert (r.targetNodeId);

    std::set<NodeId> reservedBefore;
    for (const auto id : touched)
        if (hasLatencyAutomation (id))
            reservedBefore.insert (id);

    automationRoutes = std::move (routes);
    automationTargetKeys.clear();
    for (const auto& r : automationRoutes)
        automationTargetKeys.emplace (r.targetNodeId, r.targetParamId);
    republishModulationRoutes();

    for (const auto id : touched)
        if (hasLatencyAutomation (id) != (reservedBefore.count (id) != 0))
            syncNodeLatency (id);
}

bool GraphModel::isAutomationTarget (NodeId nodeId, uint32_t paramId) const
{
    return automationTargetKeys.count ({ nodeId, paramId }) != 0;
}

bool GraphModel::hasRouteTarget (NodeId nodeId) const
{
    const auto hasNode = [nodeId] (const std::set<std::pair<NodeId, uint32_t>>& keys)
    {
        const auto it = keys.lower_bound ({ nodeId, 0 });
        return it != keys.end() && it->first == nodeId;
    };
    return hasNode (midiTargetKeys) || hasNode (automationTargetKeys);
}

void GraphModel::republishModulationRoutes()
{
    ModulationSnapshot snapshot;

    // Route-touched nodes, for refreshSubBlockFamilies.
    std::unordered_set<std::uint32_t> subBlockNodes;
    const auto markSubBlock = [&subBlockNodes] (NodeId id) { subBlockNodes.insert (toGraphNodeId (id).uid); };

    // New modulation modes, diffed after publish().
    std::map<std::pair<NodeId, uint32_t>, int> newModulated;

    // Source Quality: High is mode 2, else 1.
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

        // Chase Group mirrors and boundary ports first.
        // A Control Tunnel Out expands to every source.
        // Empty means nothing is behind it yet.
        std::vector<ResolvedModulationSource> resolvedSources;
        std::vector<NodeId> visitingTunnels;
        collectModulationSources (edge.fromNode, edge.fromPort, resolvedSources, visitingTunnels);
        if (resolvedSources.empty())
            continue;

        const auto resolvedTarget = resolveModulationTarget (edge.toNode, edge.toPort);
        if (! resolvedTarget.has_value())
            continue;   // nothing real behind the mirror or port yet.

        const auto* resolvedToDesc = getNodeDescriptor (resolvedTarget->nodeId);
        if (resolvedToDesc == nullptr)
            continue;

        // Match by resolved param id, not mappedControlPort.
        // That field names a port on edge.toNode.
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
            continue;   // no live processor to drive.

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
            route.targetNode = targetNode;   // keeps the target's processor alive, see ModulationRouter.
            route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);
            route.sourceValue = router.getOrCreateSourceValueCell (resolvedSource.nodeId, sourcePort->id);
            route.baseValue = router.getOrCreateBaseValueCell (resolvedTarget->nodeId, targetParam->id);

            // Reseed the base cell on every republish.
            // Duplicate or load can mint unwritten cells.
            // Those read 0 and collapse the knob.
            // defaultValue is always in step. Cheap.
            route.baseValue->store (targetParam->defaultValue, std::memory_order_release);

            route.liveValue = router.getOrCreateLiveValueCell (resolvedTarget->nodeId, targetParam->id);
            route.amount = edge.amount;
            route.amountCell = router.getOrCreateEdgeAmountCell (edgeId);
            route.amountCell->store (edge.amount, std::memory_order_release);

            // Only the first summed source writes the glow.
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

    // MIDI Learn routes, targets named directly.
    // Unknown or stepped targets are skipped.
    // This is the authoritative stepped-param gate.
    for (const auto& mappedRoute : midiModulationRoutes)
    {
        if (snapshot.count >= ModulationSnapshot::maxRoutes)
        {
            juce::Logger::writeToLog ("GraphModel::republishModulationRoutes: dropped MIDI mapping "
                                      + juce::String (mappedRoute.mappingId) + " - ModulationSnapshot::maxRoutes exceeded");
            break;
        }

        // A Group knob is a mirror. Its Passthrough has no params.
        auto midiRoute = mappedRoute;
        const auto resolved = resolveModulationTargetParam (mappedRoute.targetNodeId, mappedRoute.targetParamId);
        midiRoute.targetNodeId = resolved.nodeId;
        midiRoute.targetParamId = resolved.paramId;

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
            continue;   // no live processor to drive.

        ModulationRoute route;
        route.targetNode = targetNode;
        route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);

        auto* midiBlock = router.getOrCreateMidiSourceValueBlock (midiRoute.mappingId);
        route.sourceValue = midiBlock;
        route.midiSourceValueBlockForRefresh = midiBlock;
        route.midiHeldValue = router.getOrCreateMidiHeldValueCell (midiRoute.mappingId);

        route.baseValue = router.getOrCreateBaseValueCell (midiRoute.targetNodeId, targetParam->id);

        // Reseed as above. MIDI mappings never seed cells.
        route.baseValue->store (targetParam->defaultValue, std::memory_order_release);

        route.liveValue = router.getOrCreateLiveValueCell (midiRoute.targetNodeId, targetParam->id);
        route.amount = midiRoute.amount;
        route.targetRange = targetParam->range;
        route.logarithmic = targetParam->logarithmic;
        route.unipolar = midiRoute.unipolar;

        // MIDI Learn has no Quality: always Low.
        if (route.target.nativeTarget != nullptr)
            recordModulated (midiRoute.targetNodeId, targetParam->id, 1);
        // sourceRange stays [-1, 1].
        // updateMidiMappingSourceValue stores bipolar values.

        markSubBlock (midiRoute.targetNodeId);
        snapshot.routes[(size_t) snapshot.count++] = std::move (route);
    }

    // Automation routes, then inert released ones.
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

        if (targetParam == nullptr)
            return;

        auto targetNode = graph.getNodeForId (toGraphNodeId (spec.targetNodeId));
        if (targetNode == nullptr)
            return;

        AutomationRoute route;
        route.targetNode = targetNode;
        route.target = resolveParamTarget (*targetNode->getProcessor(), targetParam->id);
        route.baseValue = router.getOrCreateBaseValueCell (spec.targetNodeId, targetParam->id);
        route.baseValue->store (targetParam->defaultValue, std::memory_order_release);   // same reseed as above.
        route.liveValue = router.getOrCreateLiveValueCell (spec.targetNodeId, targetParam->id);
        route.targetRange = targetParam->range;
        route.logarithmic = targetParam->logarithmic;
        route.attached = spec.attached && spec.curve != nullptr;
        // Plugins quantize their own discrete params.
        route.stepped = targetParam->stepped && route.target.nativeTarget != nullptr;
        route.curve = spec.curve != nullptr ? spec.curve : emptyCurve;

        // Low quality: 10 ms ramp softens clip edges.
        // A High source on the param still wins.
        if (route.target.nativeTarget != nullptr && spec.curve != nullptr && ! route.stepped)
            recordModulated (spec.targetNodeId, targetParam->id, 1);

        markSubBlock (spec.targetNodeId);
        snapshot.automations[(size_t) snapshot.automationCount++] = std::move (route);
    };

    for (const auto& spec : automationRoutes)
        addAutomation (spec);
    for (const auto& spec : releasedAutomationTargets)
        addAutomation (spec);

    // Set before publish, so the plan isn't late.
    // At worst one callback holds the ramp value.
    routeSubBlockNodes = std::move (subBlockNodes);
    refreshSubBlockFamilies();

    router.publish (std::move (snapshot));

    // Notify native targets whose modulation mode changed.
    // Removed nodes resolve null and are skipped.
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
