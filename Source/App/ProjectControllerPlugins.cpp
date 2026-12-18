// Plugin nodes: descriptors, loading, restart, buses,
// editor windows and live reload.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <unordered_map>
#include <unordered_set>

namespace loom
{

// Bus 0 is "Audio In". Enabled buses add ports.
// Disabled buses still get toggle entries.
// Appends to `d`, advancing nextPortId.
//
// Size from each Bus, not getTotalNumInputChannels().
// Port order must follow bus index for channel ranges.
void ProjectController::buildPluginAudioPorts (const juce::AudioProcessor& instance, NodeDescriptor& d,
                                                PortId& nextPortId)
{
    if (auto* mainIn = instance.getBus (true, 0); mainIn != nullptr && mainIn->isEnabled())
        d.ports.push_back ({ nextPortId++, "Audio In", PortKind::Audio, PortDirection::In,
                             mainIn->getNumberOfChannels() });

    for (int busIndex = 1; busIndex < instance.getBusCount (true); ++busIndex)
    {
        auto* bus = instance.getBus (true, busIndex);
        if (bus == nullptr)
            continue;

        d.pluginInputBuses.push_back ({ busIndex, bus->getName(),
                                        bus->getDefaultLayout().size(), bus->isEnabled() });

        if (bus->isEnabled())
            d.ports.push_back ({ nextPortId++, bus->getName(), PortKind::Audio, PortDirection::In,
                                 bus->getNumberOfChannels() });
    }
}

// Built from the instance, not PluginDescription, §6.2.
// Bus state is host-driven only: JUCE's VST3 wrapper
// never reads back a plugin's kIoChanged preference.
NodeDescriptor ProjectController::buildPluginDescriptor (NodeId id, juce::Point<float> position,
                                                          const juce::AudioPluginInstance& instance,
                                                          const juce::PluginDescription& description)
{
    NodeDescriptor d;
    d.id = id;
    d.kind = NodeKind::PluginInstance;
    d.canvasPosition = position;

    // Reloading needs the file path,
    // not createIdentifierString().
    d.pluginIdentifier = description.fileOrIdentifier;
    d.pluginFormat = description.pluginFormatName == "CLAP" ? NodeDescriptor::Format::CLAP
                                                             : NodeDescriptor::Format::VST3;
    d.pluginName = description.name;
    d.pluginVendor = description.manufacturerName;

    PortId nextPortId = 1;

    buildPluginAudioPorts (instance, d, nextPortId);

    if (instance.getTotalNumOutputChannels() > 0)
        d.ports.push_back ({ nextPortId++, "Audio Out", PortKind::Audio, PortDirection::Out,
                             instance.getTotalNumOutputChannels() });

    // MIDI In, §6.2.
    if (instance.acceptsMidi())
        d.ports.push_back ({ nextPortId++, "MIDI In", PortKind::Midi, PortDirection::In, 0 });

    // MIDI Out for arpeggiators and MIDI effects.
    if (instance.producesMidi())
        d.ports.push_back ({ nextPortId++, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });

    // All parameters, so "Map parameter" can search them.
    for (auto* param : instance.getParameters())
    {
        ParamDescriptor pd;
        pd.id = static_cast<uint32_t> (param->getParameterIndex());
        pd.name = param->getName (256);
        pd.defaultValue = param->getDefaultValue();
        pd.resetValue = pd.defaultValue;   // see ParamDescriptor::resetValue.
        pd.range = { 0.0f, 1.0f };   // AudioProcessorParameter values are host-normalized.
        pd.exposed = false;
        // Never flag logarithmic by name here: plugins often
        // apply their own curve before this value.
        d.params.push_back (pd);
    }

    return d;
}

ProjectController::PluginLoadResult ProjectController::loadPluginInto (NodeId id, juce::Point<float> position,
                                                                        const juce::String& path, bool sandboxed,
                                                                        double sampleRate, int blockSize)
{
    auto prepared = prepareLoadPlugin (path, sandboxed, sampleRate, blockSize, pluginScanner);
    return finishLoadPluginInto (id, position, path, sandboxed, sampleRate, blockSize, std::move (prepared));
}

ProjectController::PluginLoadResult ProjectController::finishLoadPluginInto (
    NodeId id, juce::Point<float> position, const juce::String& path, bool sandboxed,
    double sampleRate, int blockSize, PreparedPluginLoad prepared)
{
    PluginLoadResult result;

    if (prepared.format.isEmpty())
    {
        result.error = prepared.error.isNotEmpty() ? prepared.error : ("unrecognized plugin file type: " + path);
        return result;
    }

    if (sandboxed)
    {
        if (prepared.sandboxedNode == nullptr)
        {
            result.error = prepared.error;
            juce::Logger::writeToLog ("ProjectController::finishLoadPluginInto: failed - " + result.error);
            return result;
        }

        juce::PluginDescription description;
        prepared.sandboxedNode->fillInPluginDescription (description);

        result.descriptor = buildPluginDescriptor (id, position, *prepared.sandboxedNode, description);
        result.descriptor.sandboxed = true;
        result.id = id;

        graphModel.addPluginNode (result.descriptor, std::move (prepared.sandboxedNode));
        if (auto* live = graphModel.getLiveProcessor (id))
            live->addListener (&pluginStateWatcher);
        return result;
    }

    if (prepared.error.isNotEmpty())
    {
        result.error = prepared.error;
        juce::Logger::writeToLog ("ProjectController::finishLoadPluginInto: " + result.error);
        return result;
    }

    // Already vetted by the isolated scan.
    // Reuses its description; see PluginScanner.h.
    auto loaded = pluginHost.loadPlugin (path, prepared.format, sampleRate, blockSize,
                                         prepared.description ? &*prepared.description : nullptr);
    if (loaded.instance == nullptr)
    {
        result.error = loaded.error;
        juce::Logger::writeToLog ("ProjectController::finishLoadPluginInto: failed - " + result.error);
        return result;
    }

    result.descriptor = buildPluginDescriptor (id, position, *loaded.instance, loaded.description);
    result.id = id;

    graphModel.addPluginNode (result.descriptor, std::move (loaded.instance));
    if (auto* live = graphModel.getLiveProcessor (id))
        live->addListener (&pluginStateWatcher);
    return result;
}

ProjectController::PluginLoadResult ProjectController::loadPlugin (const juce::String& path, double sampleRate,
                                                                    int blockSize, juce::Point<float> position)
{
    const NodeId id = nextNodeId++;
    auto result = loadPluginInto (id, position, path, false, sampleRate, blockSize);

    if (result.id != invalidNodeId)
        projectState.addNode (result.descriptor);

    return result;
}

ProjectController::PluginLoadResult ProjectController::loadPluginSandboxed (const juce::String& path, double sampleRate,
                                                                             int blockSize, juce::Point<float> position)
{
    const NodeId id = nextNodeId++;
    auto result = loadPluginInto (id, position, path, true, sampleRate, blockSize);

    if (result.id != invalidNodeId)
        projectState.addNode (result.descriptor);

    return result;
}

ProjectController::PluginLoadResult ProjectController::instantiatePlugin (NodeId id, const juce::String& path,
                                                                           bool sandboxed, double sampleRate,
                                                                           int blockSize)
{
    PluginLoadResult result;

    const auto* existing = graphModel.getNodeDescriptor (id);
    if (existing == nullptr || existing->kind != NodeKind::PluginInstance)
    {
        result.error = "not an empty plugin node: " + juce::String (id);
        return result;
    }

    // loadPluginInto() would reset group membership to root.
    const NodeId parentGroupId = existing->parentGroupId;

    result = loadPluginInto (id, existing->canvasPosition, path, sandboxed, sampleRate, blockSize);

    if (result.id != invalidNodeId)
    {
        result.descriptor.parentGroupId = parentGroupId;
        graphModel.setNodeParentGroup (id, parentGroupId);
        projectState.replaceNode (result.descriptor);
    }

    return result;
}

ProjectController::PluginLoadResult ProjectController::finishInstantiatePlugin (
    NodeId id, const juce::String& path, bool sandboxed, double sampleRate, int blockSize,
    PreparedPluginLoad prepared, bool joinNodeAdd)
{
    PluginLoadResult result;

    // Re-check: the node may be gone or filled by now.
    const auto* existing = graphModel.getNodeDescriptor (id);
    if (existing == nullptr || existing->kind != NodeKind::PluginInstance || existing->pluginIdentifier.isNotEmpty())
    {
        result.error = "not an empty plugin node: " + juce::String (id);
        return result;
    }

    // Preserve the group, as in instantiatePlugin().
    const NodeId parentGroupId = existing->parentGroupId;
    const auto position = existing->canvasPosition;

    result = finishLoadPluginInto (id, position, path, sandboxed, sampleRate, blockSize, std::move (prepared));

    if (result.id != invalidNodeId)
    {
        // Apply the plugin's "default" preset, same undo step.
        NodeDescriptor defaultPreset;
        if (applyDefaultPresetToLoadedPlugin (id, path, defaultPreset))
        {
            result.descriptor = *graphModel.getNodeDescriptor (id);
            result.descriptor.pluginState = defaultPreset.pluginState;
        }

        result.descriptor.parentGroupId = parentGroupId;
        graphModel.setNodeParentGroup (id, parentGroupId);
        projectState.replaceNode (result.descriptor, joinNodeAdd);
    }

    return result;
}

void ProjectController::simulatePluginCrash (NodeId id)
{
    if (auto* node = dynamic_cast<SandboxedPluginNode*> (graphModel.getLiveProcessor (id)))
        node->simulateCrash();
}

bool ProjectController::hasPluginCrashed (NodeId id) const
{
    if (auto* node = dynamic_cast<SandboxedPluginNode*> (graphModel.getLiveProcessor (id)))
        return node->hasCrashed();

    return false;
}

bool ProjectController::restartPlugin (NodeId id, double sampleRate, int blockSize)
{
    auto* old = dynamic_cast<SandboxedPluginNode*> (graphModel.getLiveProcessor (id));
    if (old == nullptr)
        return false;

    const auto path = old->getPluginPath();
    const auto format = old->getPluginFormatName();
    const auto cachedValues = old->getCachedParamValues();

    // Last full state seen, else the project's stored one.
    juce::MemoryBlock lastState;
    old->getStateInformation (lastState);
    if (lastState.isEmpty())
        if (const auto* desc = graphModel.getNodeDescriptor (id))
            lastState = desc->pluginState;

    juce::String error;
    auto fresh = SandboxedPluginNode::create (path, format, sampleRate, blockSize, error);

    if (fresh == nullptr)
    {
        juce::Logger::writeToLog ("ProjectController::restartPlugin: node " + juce::String (id)
                                  + " failed to reload - " + error);
        return false;
    }

    // Set before replaceLiveProcessor(): its prepareToPlay
    // seeds shared memory from cached values.
    // Full state first, then newer cached knob values.
    if (lastState.getSize() > 0)
        fresh->setStateInformation (lastState.getData(), (int) lastState.getSize());

    fresh->applyCachedParamValues (cachedValues);

    // Same buses, so ports and cables still match.
    for (int i = 1; i < fresh->getBusCount (true); ++i)
        if (auto* oldBus = old->getBus (true, i))
            if (auto* bus = fresh->getBus (true, i))
                bus->enable (oldBus->isEnabled());

    graphModel.replaceLiveProcessor (id, std::move (fresh));
    if (auto* live = graphModel.getLiveProcessor (id))
        live->addListener (&pluginStateWatcher);
    return true;
}

bool ProjectController::setPluginBusEnabled (NodeId id, int busIndex, bool enabled)
{
    if (refuseFrozenEdit (id, "setPluginBusEnabled"))
        return false;

    if (! graphModel.setPluginBusEnabled (id, busIndex, enabled))
        return false;

    // Re-derive all ports: plugins may adjust other buses.
    auto* desc = graphModel.getNodeDescriptor (id);
    auto* processor = graphModel.getLiveProcessor (id);
    if (desc == nullptr || processor == nullptr)
        return false;

    NodeDescriptor rebuilt = *desc;
    rebuilt.ports.clear();
    rebuilt.pluginInputBuses.clear();

    PortId nextPortId = 1;
    buildPluginAudioPorts (*processor, rebuilt, nextPortId);

    if (processor->getTotalNumOutputChannels() > 0)
        rebuilt.ports.push_back ({ nextPortId++, "Audio Out", PortKind::Audio, PortDirection::Out,
                                   processor->getTotalNumOutputChannels() });

    if (processor->acceptsMidi())
        rebuilt.ports.push_back ({ nextPortId++, "MIDI In", PortKind::Midi, PortDirection::In, 0 });

    if (processor->producesMidi())
        rebuilt.ports.push_back ({ nextPortId++, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });

    // Unchanged ports keep their ids, so their cables survive.
    // Fresh numbering shifted Audio Out onto a new input.
    PortId nextFreeId = 1;
    for (const auto& p : desc->ports)
        nextFreeId = juce::jmax (nextFreeId, (PortId) (p.id + 1));

    std::vector<PortDescriptor> ports;
    std::unordered_set<PortId> claimed;
    for (auto port : rebuilt.ports)
    {
        const auto old = std::find_if (desc->ports.begin(), desc->ports.end(), [&] (const PortDescriptor& p)
        {
            return p.kind == port.kind && p.direction == port.direction && p.name == port.name
                   && claimed.count (p.id) == 0;
        });

        port.id = old != desc->ports.end() ? old->id : nextFreeId++;
        claimed.insert (port.id);
        ports.push_back (port);
    }

    // Mapped param mod ports don't come from the buses.
    for (const auto& p : desc->ports)
        if (p.kind == PortKind::Control)
            ports.push_back (p);

    std::vector<EdgeId> touching;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == id || edge.toNode == id)
            touching.push_back (edgeId);

    graphModel.setNodePorts (id, ports, rebuilt.pluginInputBuses);
    projectState.setNodePorts (id, ports, rebuilt.pluginInputBuses);

    for (const auto edgeId : touching)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    return true;
}

void ProjectController::reloadLivePluginNodes (double sampleRate, int blockSize,
                                               const std::unordered_map<NodeId, juce::MemoryBlock>& capturedLiveStates,
                                               const std::unordered_set<NodeId>& touchedNodeIds)
{
    // Snapshot first: addPluginNode() writes into the map.
    // Nodes still live need no reload.
    std::vector<NodeDescriptor> pluginDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::PluginInstance && graphModel.getLiveProcessor (id) == nullptr)
            pluginDescriptors.push_back (desc);

    for (const auto& desc : pluginDescriptors)
    {
        // desc.pluginState is only written at save, so stale.
        // Untouched nodes get captured live state instead.
        // So undo doesn't reset other plugins.
        const auto capturedIt = capturedLiveStates.find (desc.id);
        const bool nodeUntouched = touchedNodeIds.count (desc.id) == 0
                                   && capturedIt != capturedLiveStates.end();
        reloadPluginNode (desc, sampleRate, blockSize, nodeUntouched ? capturedIt->second : desc.pluginState);
    }
}

bool ProjectController::reloadPluginNode (const NodeDescriptor& desc, double sampleRate, int blockSize,
                                          const juce::MemoryBlock& stateToApply)
{
    const auto format = PluginHost::formatNameForPath (desc.pluginIdentifier);
    if (format.isEmpty())
    {
        juce::Logger::writeToLog ("ProjectController::reloadPluginNode: unrecognized plugin file type, "
                                  "leaving node " + juce::String (desc.id) + " metadata-only: " + desc.pluginIdentifier);
        return false;
    }

    // Sandboxed nodes stay sandboxed; no pre-scan needed.
    if (desc.sandboxed)
    {
        juce::String error;
        auto node = SandboxedPluginNode::create (desc.pluginIdentifier, format, sampleRate, blockSize, error);

        if (node == nullptr)
        {
            juce::Logger::writeToLog ("ProjectController::reloadPluginNode: sandboxed node "
                                      + juce::String (desc.id) + " failed to reload, leaving it metadata-only: " + error);
            return false;
        }

        for (const auto& bus : desc.pluginInputBuses)
            if (bus.enabled)
                if (auto* liveBus = node->getBus (true, bus.busIndex))
                    liveBus->enable (true);

        // Applied after the add, via the raw pointer.
        auto* rawNode = node.get();
        graphModel.addPluginNode (desc, std::move (node));

        if (stateToApply.getSize() > 0)
            rawNode->setStateInformation (stateToApply.getData(), (int) stateToApply.getSize());

        rawNode->addListener (&pluginStateWatcher);
        return true;
    }

    juce::String scanError;
    std::optional<juce::PluginDescription> scannedDescription;
    if (! pluginScanner.scanIsolated (desc.pluginIdentifier, format, scanError, 10000, &scannedDescription))
    {
        juce::Logger::writeToLog ("ProjectController::reloadPluginNode: node " + juce::String (desc.id)
                                  + " failed an isolated scan, leaving it metadata-only: " + scanError);
        return false;
    }

    auto loaded = pluginHost.loadPlugin (desc.pluginIdentifier, format, sampleRate, blockSize,
                                         scannedDescription ? &*scannedDescription : nullptr);
    if (loaded.instance == nullptr)
    {
        juce::Logger::writeToLog ("ProjectController::reloadPluginNode: node " + juce::String (desc.id)
                                  + " failed to reload, leaving it metadata-only: " + loaded.error);
        return false;
    }

    // Re-enable buses before going live, so ports match.
    // Not live yet, so no audio thread to guard.
    for (const auto& bus : desc.pluginInputBuses)
        if (bus.enabled)
            if (auto* liveBus = loaded.instance->getBus (true, bus.busIndex))
                liveBus->enable (true);

    // setStateInformation() must run AFTER addPluginNode's
    // prepareToPlay(). Before it, CLAP silently loses state.
    auto* rawInstance = loaded.instance.get();
    graphModel.addPluginNode (desc, std::move (loaded.instance));

    if (stateToApply.getSize() > 0)
        rawInstance->setStateInformation (stateToApply.getData(), (int) stateToApply.getSize());

    // Attached last, so this restore never reads as an edit.
    rawInstance->addListener (&pluginStateWatcher);

    return true;
}

bool ProjectController::reloadMetadataOnlyPlugin (NodeId id, double sampleRate, int blockSize)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PluginInstance || desc->pluginIdentifier.isEmpty()
        || graphModel.getLiveProcessor (id) != nullptr || isNodeFrozen (id))
        return false;

    // addPluginNode overwrites the descriptor map entry.
    const NodeDescriptor snapshot = *desc;
    return reloadPluginNode (snapshot, sampleRate, blockSize, snapshot.pluginState);
}

void ProjectController::setPluginGuiStateCallback (std::function<void (NodeId, bool)> cb)
{
    pluginGuiManager.setStateChangedCallback ([this, cb = std::move (cb)] (NodeId id, bool visible)
    {
        // Autosave must still capture edits made in that window.
        if (! visible)
            saveTouchedTracker.touchedNodeIds.insert (id);

        if (cb)
            cb (id, visible);
    });
}

void ProjectController::collectPluginStateChanges()
{
    pluginStateWatcher.drain ([this] (const juce::AudioProcessor* changed)
    {
        for (const auto& [id, desc] : graphModel.getAllNodes())
        {
            if (desc.kind != NodeKind::PluginInstance)
                continue;

            auto* live = graphModel.getLiveProcessor (id);
            if (live != nullptr && (changed == nullptr || live == changed))
            {
                saveTouchedTracker.touchedNodeIds.insert (id);
                dirty = true;
            }
        }
    });
}

bool ProjectController::showPluginGui (NodeId id)
{
    // Frozen plugins are locked; no editor window.
    if (isNodeFrozen (id))
        return false;

    return pluginGuiManager.showEditor (id, graphModel.getLiveProcessor (id));
}

void ProjectController::hidePluginGui (NodeId id)
{
    pluginGuiManager.hideEditor (id);
}

std::vector<ProjectController::ParamChange> ProjectController::syncPluginParams()
{
    // Thin wrapper kept for hosting tests.
    return pollAllNodeState().pluginParamChanges;
}

std::vector<ProjectController::CrashStateChange> ProjectController::syncPluginCrashState()
{
    std::vector<CrashStateChange> changes;

    for (const auto& [id, descriptor] : graphModel.getAllNodes())
    {
        if (descriptor.kind != NodeKind::PluginInstance || ! descriptor.sandboxed)
            continue;

        const bool crashed = hasPluginCrashed (id);
        const auto it = lastKnownCrashedState.find (id);

        if (it == lastKnownCrashedState.end() || it->second != crashed)
        {
            lastKnownCrashedState[id] = crashed;
            changes.push_back ({ id, crashed });
        }
    }

    return changes;
}

} // namespace loom
