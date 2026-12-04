// Plugin nodes: descriptors, loading (in-process and sandboxed),
// crash/restart, bus toggles, editor windows and the live reload
// after undo or project load.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <unordered_map>
#include <unordered_set>

namespace loom
{

// M11: builds the input-side ports for a plugin node — bus 0 (main) as the
// existing plain "Audio In" name, then one more port per *enabled* bus
// beyond it, named after the bus itself (e.g. "Sidechain"). Every declared
// bus beyond 0, enabled or not, gets a PluginBusDescriptor entry so the UI
// can offer a toggle for it even while disabled (and thus port-less).
// Shared between buildPluginDescriptor (initial load) and
// ProjectController::setPluginBusEnabled (after a toggle), which is also
// why this appends to `d.ports`/`d.pluginInputBuses` and advances
// `nextPortId` rather than owning the whole NodeDescriptor itself — the
// caller decides what else goes around it (Audio Out, MIDI ports).
//
// Sized from each Bus object directly (AudioProcessor::Bus::
// getNumberOfChannels()) rather than getTotalNumInputChannels(), since that
// call now sums across every enabled input bus, not just the main one.
// Ordering matters and is safe: GraphModel::audioChannelRangeForPort
// assigns each audio port a contiguous channel range by walking
// NodeDescriptor::ports in order, and JUCE numbers a processor's channels
// contiguously by bus index — so pushing bus 0's port before bus 1+'s keeps
// that helper correct with no changes there.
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

// M5, §6.2: "Ports — audio in/out and MIDI in ... taken straight from
// NodeDescriptor.ports". Built from the *instantiated* instance's actual
// channel counts, not PluginDescription's — the description reflects what
// the plugin advertised before JUCE picked a concrete default bus layout;
// the instance reflects what's actually there to wire.
//
// M11: originally collapsed every input bus into one "Audio In" port (a
// DESIGN NOTE that used to live here punted on a sidechain-style second
// input bus, citing GraphModel's audioChannelRangeForPort as needing
// graph-side changes; that helper turned out to already be generic enough).
// Now delegates to buildPluginAudioPorts, which emits one port per enabled
// input bus instead. Deliberately still a host-driven model, not one that
// reacts to the plugin's own GUI: JUCE's VST3 host wrapper doesn't pull a
// plugin's restartComponent(kIoChanged)-signaled bus preference back into
// its own
// cached Bus state (confirmed against ThirdParty/JUCE's
// juce_VST3PluginFormatImpl.h), so the only bus state Loom can ever
// trust is the one it set itself via ProjectController::setPluginBusEnabled.
NodeDescriptor ProjectController::buildPluginDescriptor (NodeId id, juce::Point<float> position,
                                                          const juce::AudioPluginInstance& instance,
                                                          const juce::PluginDescription& description)
{
    NodeDescriptor d;
    d.id = id;
    d.kind = NodeKind::PluginInstance;
    d.canvasPosition = position;

    // M8, §7: fileOrIdentifier, not createIdentifierString() (an opaque
    // "format-name" hash string meant for matching against a KnownPluginList
    // this project doesn't have) - this project always loads a plugin
    // directly from a file path (PluginHost::loadPlugin, PluginScanner), so
    // the path itself is the only thing that can actually reload it on
    // project load. Confirmed fileOrIdentifier holds exactly that path for
    // both formats this project hosts: JUCE's own VST3PluginFormat sets it
    // to the .vst3 bundle path, and ClapPluginFormat (§2.2) sets it to the
    // .clap file path (see ClapPluginFormat.cpp's fillDescriptionFromClap).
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

    // §6.2 lists "MIDI in" as a port kind a plugin node can have. From M10,
    // GraphModel::wireLiveConnection actually wires a Midi-kind edge (a
    // single AudioProcessorGraph::midiChannelIndex connection, not a
    // per-channel loop) rather than only recording it as metadata — see its
    // own comment. Typically fed by a PianoRoll node's "MIDI Out".
    if (instance.acceptsMidi())
        d.ports.push_back ({ nextPortId++, "MIDI In", PortKind::Midi, PortDirection::In, 0 });

    // M10 polish: the symmetric case — a plugin that produces MIDI (an
    // arpeggiator, a MIDI effect) had no port to route that output through
    // until now. Zero graph-side changes needed:
    // GraphModel::wireLiveConnection already wires any PortKind::Midi edge
    // generically via a single midiChannelIndex connection regardless of
    // node kind, on both the source and destination side.
    if (instance.producesMidi())
        d.ports.push_back ({ nextPortId++, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });

    // Every parameter, not just the ones that end up exposed — §6.2's "Map
    // parameter" action needs the full list to search, and exposed starts
    // false for all of them until the user maps one onto the macro strip.
    for (auto* param : instance.getParameters())
    {
        ParamDescriptor pd;
        pd.id = static_cast<uint32_t> (param->getParameterIndex());
        pd.name = param->getName (256);
        pd.defaultValue = param->getDefaultValue();
        pd.resetValue = pd.defaultValue;   // see ParamDescriptor::resetValue's own comment
        pd.range = { 0.0f, 1.0f };   // AudioProcessorParameter values are host-normalized
        pd.exposed = false;
        // Deliberately NOT isLogarithmicParamName here, unlike the native
        // case above (buildDescriptor) - a plugin's host-normalized [0,1]
        // range tells Loom nothing about the plugin's own real-unit curve,
        // and plenty of plugins already map a "Frequency"/"Cutoff"-named
        // param logarithmically internally before this value ever reaches
        // us. Flagging it here on a name match alone would stack Loom's own
        // log-fraction modulation/knob curve on top of a curve the plugin
        // already applied, which is wrong more often than it's right and
        // has no way to be told apart from here. Stays false
        // (ParamDescriptor's own default) for every plugin param.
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
        return result;
    }

    if (prepared.error.isNotEmpty())
    {
        result.error = prepared.error;
        juce::Logger::writeToLog ("ProjectController::finishLoadPluginInto: " + result.error);
        return result;
    }

    // §2.1/§8 M6 (extended to CLAP by M7, §7): prepared.error above already
    // covers an unusable plugin, so this in-process load only ever reaches a
    // plugin that already passed the isolated scan. It reuses the
    // description that scan reported instead of scanning again on the
    // message thread (see PluginScanner.h's DESIGN NOTE).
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

    // Captured before loadPluginInto() below, which rebuilds the descriptor
    // from scratch via buildPluginDescriptor() - that function has no notion
    // of group membership (it only knows the live AudioPluginInstance), so
    // GraphModel::addPluginNode() inside it would otherwise silently reset
    // this node back to the project root.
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

    // Re-checked here rather than trusting a check MainComponent might have
    // made before dispatching prepareLoadPlugin() to a background thread —
    // the node this id names can have been removed (or never existed)
    // while that background load was still in flight.
    const auto* existing = graphModel.getNodeDescriptor (id);
    if (existing == nullptr || existing->kind != NodeKind::PluginInstance)
    {
        result.error = "not an empty plugin node: " + juce::String (id);
        return result;
    }

    // Same parentGroupId-preservation rationale as instantiatePlugin() above.
    const NodeId parentGroupId = existing->parentGroupId;
    const auto position = existing->canvasPosition;

    result = finishLoadPluginInto (id, position, path, sandboxed, sampleRate, blockSize, std::move (prepared));

    if (result.id != invalidNodeId)
    {
        // Auto-apply this plugin's own "default" node preset, if the user
        // saved one — the plugin equivalent of addNodeWithDefaultPreset()'s
        // native path. Done before the single replaceNode() below so the
        // whole palette drop remains one undo step. On success the graph's
        // descriptor now carries the preset's param values; re-read it and
        // fold the captured state blob back in (buildPluginDescriptor's
        // pluginState is empty), same shape createNodeFromPreset() uses.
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

    // The crashed node answers with the last full state it saw (a load, a
    // save, an autosave). Failing that, the state the project last stored.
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

    // Before handing `fresh` to the graph — GraphModel::replaceLiveProcessor
    // -> AudioProcessorGraph::addNode() is what calls prepareToPlay() on it
    // (see GraphModel::addLiveNode's precedent: every live node in this
    // project is prepared by the graph, never by its caller), which is what
    // seeds the freshly-attached shared region from each SandboxParameter's
    // *current* cached value — see SandboxedPluginNode::prepareToPlay's
    // seeding loop. Applying the old node's values here, first, is what
    // makes that seeding step actually restore them.
    //
    // The full state goes first: it restores everything the plugin keeps
    // outside its parameters. The cached values then go on top, since a
    // knob moved after that state was captured is newer than it. State
    // needs only the live child, not the attach.
    if (lastState.getSize() > 0)
        fresh->setStateInformation (lastState.getData(), (int) lastState.getSize());

    fresh->applyCachedParamValues (cachedValues);

    graphModel.replaceLiveProcessor (id, std::move (fresh));
    return true;
}

bool ProjectController::setPluginBusEnabled (NodeId id, int busIndex, bool enabled)
{
    if (refuseFrozenEdit (id, "setPluginBusEnabled"))
        return false;

    if (! graphModel.setPluginBusEnabled (id, busIndex, enabled))
        return false;

    // The toggle above already updated the *live* processor's bus layout —
    // re-derive the descriptor's ports/pluginInputBuses from it the same
    // way buildPluginDescriptor does at load time, via the shared helper,
    // rather than hand-patching just the one bus that changed (a plugin is
    // free to reject/adjust neighboring buses' channel counts when one
    // changes, so a full re-derive is the only way to stay honest).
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

    graphModel.setNodePorts (id, rebuilt.ports, rebuilt.pluginInputBuses);
    projectState.setNodePorts (id, rebuilt.ports, rebuilt.pluginInputBuses);
    return true;
}

void ProjectController::reloadLivePluginNodes (double sampleRate, int blockSize,
                                               const std::unordered_map<NodeId, juce::MemoryBlock>& capturedLiveStates,
                                               const std::unordered_set<NodeId>& touchedNodeIds)
{
    // Snapshot first, then mutate graphModel from the snapshot — not while
    // range-for-iterating graphModel.getAllNodes() directly, since
    // addPluginNode() below writes into that same map.
    // A node that already has a live processor is one undo/redo kept
    // running (GraphModel::clear()'s keep set); it needs no reload.
    std::vector<NodeDescriptor> pluginDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::PluginInstance && graphModel.getLiveProcessor (id) == nullptr)
            pluginDescriptors.push_back (desc);

    for (const auto& desc : pluginDescriptors)
    {
        // GraphModel::clear() (already called via loadInto() before this
        // method runs) unconditionally destroyed every plugin's OLD live
        // processor, touched by the undo/redo transaction or not - a fresh
        // instance must always be created below, there is no "leave the old
        // one alone" option. What CAN be chosen is which state blob to
        // apply to that fresh instance: `desc.pluginState` (from the tree
        // this resync just loaded) is only ever written at an explicit
        // save (see saveProjectToFile()), so it's stale or empty for a node
        // that was never saved - using it unconditionally is what used to
        // make undo/redo visibly reset every OTHER plugin's live parameters
        // on every step. `touchedNodeIds` (this undo/redo transaction's own
        // ValueTree::Listener capture - see undo()/redo()'s own comment)
        // names exactly the node(s) this specific step actually changed;
        // for anything NOT in that set, this node's own pre-resync captured
        // live state is reapplied instead - guaranteed fresh, so it comes
        // back exactly as it already sounded rather than snapping to a
        // stale/empty saved patch.
        const auto capturedIt = capturedLiveStates.find (desc.id);
        const bool nodeUntouched = touchedNodeIds.count (desc.id) == 0
                                   && capturedIt != capturedLiveStates.end();
        const juce::MemoryBlock& stateToApply = nodeUntouched ? capturedIt->second : desc.pluginState;

        const auto format = PluginHost::formatNameForPath (desc.pluginIdentifier);
        if (format.isEmpty())
        {
            juce::Logger::writeToLog ("ProjectController::reloadLivePluginNodes: unrecognized plugin file type, "
                                      "leaving node " + juce::String (desc.id) + " metadata-only: " + desc.pluginIdentifier);
            continue;
        }

        // M9, §5.3/§8: a node loaded via loadPluginSandboxed() must come
        // back the same way, or a mere undo/redo would silently trade away
        // the crash isolation the user asked for. SandboxedPluginNode's own
        // process *is* the isolation boundary (see its class comment), so
        // unlike the in-process branch below, this skips PluginScanner's
        // separate pre-scan entirely.
        if (desc.sandboxed)
        {
            juce::String error;
            auto node = SandboxedPluginNode::create (desc.pluginIdentifier, format, sampleRate, blockSize, error);

            if (node == nullptr)
            {
                juce::Logger::writeToLog ("ProjectController::reloadLivePluginNodes: sandboxed node "
                                          + juce::String (desc.id) + " failed to reload, leaving it metadata-only: " + error);
                continue;
            }

            // State crosses the sandbox's control channel, so it works
            // whether or not addPluginNode() has prepared and attached the
            // node yet. Applied after the add, against the raw pointer
            // captured here before ownership moves into the graph.
            auto* rawNode = node.get();
            graphModel.addPluginNode (desc, std::move (node));

            if (stateToApply.getSize() > 0)
                rawNode->setStateInformation (stateToApply.getData(), (int) stateToApply.getSize());

            continue;
        }

        juce::String scanError;
        std::optional<juce::PluginDescription> scannedDescription;
        if (! pluginScanner.scanIsolated (desc.pluginIdentifier, format, scanError, 10000, &scannedDescription))
        {
            juce::Logger::writeToLog ("ProjectController::reloadLivePluginNodes: node " + juce::String (desc.id)
                                      + " failed an isolated scan, leaving it metadata-only: " + scanError);
            continue;
        }

        auto loaded = pluginHost.loadPlugin (desc.pluginIdentifier, format, sampleRate, blockSize,
                                             scannedDescription ? &*scannedDescription : nullptr);
        if (loaded.instance == nullptr)
        {
            juce::Logger::writeToLog ("ProjectController::reloadLivePluginNodes: node " + juce::String (desc.id)
                                      + " failed to reload, leaving it metadata-only: " + loaded.error);
            continue;
        }

        // M11: reapply any persisted sidechain-style bus enablement before
        // this instance goes live — a freshly instantiated plugin otherwise
        // starts every non-main bus at whatever its format's own default
        // is (usually disabled), which would leave `desc.ports` (persisted,
        // already includes the enabled bus's port) mismatched against what
        // the live processor actually has channels for. Must happen here,
        // not via GraphModel::setPluginBusEnabled's suspend/rebuild dance —
        // this instance isn't live yet (addPluginNode() below is what adds
        // it and calls prepareToPlay() with the resulting layout), so
        // there's no concurrent audio thread to guard against.
        for (const auto& bus : desc.pluginInputBuses)
            if (bus.enabled)
                if (auto* liveBus = loaded.instance->getBus (true, bus.busIndex))
                    liveBus->enable (true);

        // addPluginNode() -> AudioProcessorGraph::addNode() is what calls
        // prepareToPlay() on this instance (same precedent the sandboxed
        // branch above already documents) - setStateInformation() must run
        // AFTER that, against the raw pointer captured here before
        // ownership moves into the graph, not before. Calling it on a
        // still-unattached/unprepared instance was a real, pre-existing bug
        // this pass found: for the CLAP fixture at least, a pre-attach
        // setStateInformation() either no-ops or gets silently clobbered
        // once prepareToPlay()/activate() actually runs afterward, so a
        // captured state (e.g. an untouched node's own pre-resync value —
        // see this method's own comment above on `stateToApply`) was
        // silently discarded and the plugin came back at its constructed
        // default instead, on EVERY reload through this branch, not just
        // the untouched-node case newly introduced here.
        auto* rawInstance = loaded.instance.get();
        graphModel.addPluginNode (desc, std::move (loaded.instance));

        if (stateToApply.getSize() > 0)
            rawInstance->setStateInformation (stateToApply.getData(), (int) stateToApply.getSize());
    }
}

void ProjectController::setPluginGuiStateCallback (std::function<void (NodeId, bool)> cb)
{
    pluginGuiManager.setStateChangedCallback (std::move (cb));
}

bool ProjectController::showPluginGui (NodeId id)
{
    // A frozen plugin is locked; its window would let the user edit it.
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
    // Thin wrapper — see this method's own doc comment in ProjectController.h
    // for why it survives pollAllNodeState() consolidating the timer's own
    // call site: PluginHostingTests.cpp/ClapHostingTests.cpp call it
    // directly, so it can't just be deleted like the other 10 that had no
    // caller outside this file and the bridge modules.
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
