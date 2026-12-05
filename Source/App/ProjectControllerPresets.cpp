// Node and Group presets: save, load, rename, delete.
// Also default presets for freshly loaded plugins.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <unordered_set>

namespace loom
{

namespace
{
    constexpr const char* presetRootTag = "LoomPreset";
    constexpr const char* presetNameProperty = "name";

    // A separate format from single-node presets.
    constexpr const char* groupPresetRootTag = "LoomGroupPreset";
    // Stored explicitly; it can't be recovered otherwise.
    constexpr const char* groupPresetTopNodeIdProperty = "topNodeId";

    // Collects members recursively. Caller adds `groupId`.
    void collectGroupMembers (const GraphModel& graphModel, NodeId groupId, std::unordered_set<NodeId>& captured)
    {
        for (const auto& [id, desc] : graphModel.getAllNodes())
        {
            if (desc.parentGroupId != groupId)
                continue;

            captured.insert (id);
            if (desc.kind == NodeKind::Group)
                collectGroupMembers (graphModel, id, captured);
        }
    }
}

ProjectController::PresetSaveResult ProjectController::saveNodeAsPreset (NodeId id, juce::File presetsRoot,
                                                                        juce::String forcedName)
{
    PresetSaveResult result;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
    {
        result.error = "unknown node: " + juce::String (id);
        return result;
    }

    if (desc->kind == NodeKind::Group || desc->kind == NodeKind::GroupInput || desc->kind == NodeKind::GroupOutput)
    {
        result.error = "this node kind cannot be saved as a preset";
        return result;
    }

    NodeDescriptor snapshot = *desc;

    // Capture live state; descriptor's is usually stale.
    if (snapshot.kind == NodeKind::PluginInstance)
        if (auto* live = graphModel.getLiveProcessor (id))
        {
            juce::MemoryBlock state;
            live->getStateInformation (state);
            snapshot.pluginState = state;
        }

    snapshot.id = invalidNodeId;
    snapshot.canvasPosition = {};
    snapshot.parentGroupId = invalidNodeId;

    const auto groupFolder = presetGroupFolder (presetsRoot, snapshot.kind, snapshot.pluginIdentifier);

    juce::String displayName;
    juce::File file;
    const auto forced = forcedName.trim();
    if (forced.isNotEmpty())
    {
        // "Make Default" overwrites, dropping the node label.
        displayName = forced;
        snapshot.name = {};

        for (const auto& e : listPresetsInGroup (groupFolder))
            if (e.name.equalsIgnoreCase (forced))
            {
                file = juce::File (e.path);
                break;
            }

        if (file == juce::File())
            file = uniquePresetFile (groupFolder, displayName);
    }
    else
    {
        // Node's name, else the "Preset N" sequence.
        const auto nodeName = desc->name.trim();
        displayName = nodeName.isNotEmpty() ? nextAvailablePresetName (groupFolder, nodeName)
                                            : nextAvailablePresetName (groupFolder);
        file = uniquePresetFile (groupFolder, displayName);
    }

    juce::ValueTree root { presetRootTag };
    root.setProperty (presetNameProperty, displayName, nullptr);
    root.appendChild (ProjectState::nodeDescriptorToValueTree (snapshot), nullptr);

    if (! file.replaceWithText (root.toXmlString()))
    {
        result.error = "failed to write preset file (disk full or permissions?)";
        return result;
    }

    result.ok = true;
    result.name = displayName;
    result.path = file.getFullPathName();
    return result;
}

NodeId ProjectController::createNodeFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                                 NodeId parentGroupId, double sampleRate, int blockSize)
{
    auto root = juce::ValueTree::fromXml (presetFile.loadFileAsString());
    if (! root.isValid() || ! root.hasType (presetRootTag) || root.getNumChildren() == 0)
    {
        juce::Logger::writeToLog ("ProjectController::createNodeFromPreset: missing or corrupt preset file: "
                                  + presetFile.getFullPathName());
        return invalidNodeId;
    }

    ProjectState::migrateLegacyParams (root);
    ProjectState::migrateRetiredSaturationNodes (root);
    ProjectState::addMissingCurveLfoParams (root);
    ProjectState::addMissingAudioSwitchParams (root);
    ProjectState::addMissingMidiOutputParams (root);
    ProjectState::addMissingPianoInputParams (root);
    ProjectState::addMissingSamplerParams (root);
    ProjectState::migrateMeterParams (root);
    ProjectState::dropDeadGroupMirrors (root);
    ProjectState::addMissingScaleFitParts (root);
    ProjectState::addMissingPianoRollParts (root);

    const NodeDescriptor preset = ProjectState::nodeDescriptorFromValueTree (root.getChild (0));

    const NodeId newId = nextNodeId++;
    NodeDescriptor copy = preset;
    copy.id = newId;
    copy.clearFreeze();
    copy.canvasPosition = position;
    copy.parentGroupId = parentGroupId;

    // Presets start outside the Overview.
    // Cleared at load: files may be hand-written.
    copy.inOverview = false;
    copy.overviewPosition = {};

    if (copy.kind == NodeKind::PluginInstance && copy.pluginIdentifier.isNotEmpty())
    {
        const auto loadResult = loadPluginInto (newId, position, copy.pluginIdentifier, copy.sandboxed,
                                                sampleRate, blockSize);
        if (loadResult.id == invalidNodeId)
        {
            juce::Logger::writeToLog ("ProjectController::createNodeFromPreset: failed to load plugin for preset "
                                      + presetFile.getFullPathName() + ": " + loadResult.error);
            return invalidNodeId;
        }

        auto* liveCopy = graphModel.getLiveProcessor (newId);
        if (copy.pluginState.getSize() > 0 && liveCopy != nullptr)
            liveCopy->setStateInformation (copy.pluginState.getData(), (int) copy.pluginState.getSize());

        for (const auto& bus : copy.pluginInputBuses)
            if (bus.enabled && ! setPluginBusEnabled (newId, bus.busIndex, true))
                juce::Logger::writeToLog ("ProjectController::createNodeFromPreset: failed to re-enable bus "
                                          + juce::String (bus.busIndex) + " on preset node " + juce::String (newId));

        // Apply the preset's param values to the fresh plugin.
        for (const auto& p : copy.params)
        {
            graphModel.setParamExposed (newId, p.id, p.exposed);
            if (liveCopy != nullptr)
                if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                    graphModel.setParam (newId, p.id, liveParam->getValue());
        }

        copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the preset.
        copy.pluginState = preset.pluginState;
        copy.name = preset.name;
        copy.parentGroupId = parentGroupId;
        graphModel.setNodeParentGroup (newId, parentGroupId);
    }
    else
    {
        graphModel.addNode (copy);   // re-applies params and notes generically.

        if (nodeKindHoldsSample (copy.kind) && copy.samplePath.isNotEmpty()
            && ! loadSample (newId, juce::File (copy.samplePath)))
            juce::Logger::writeToLog ("ProjectController::createNodeFromPreset: failed to reload sample for preset "
                                      + presetFile.getFullPathName() + ": " + lastSampleError);

        if (copy.kind == NodeKind::DrumKit)
            pushDrumKitLive (newId);

        // Open the saved device, else it only looks selected.
        openLiveMidiDevice (newId, copy);

        copy = *graphModel.getNodeDescriptor (newId);
    }

    // One undo step. For Samplers, addNode() first
    // detaches loadSample()'s child.
    projectState.addNode (copy);
    return newId;
}

bool ProjectController::applyDefaultPresetToLoadedPlugin (NodeId id, const juce::String& pluginIdentifier,
                                                          NodeDescriptor& presetOut)
{
    const auto file = defaultPresetFile (presetGroupFolder (presetsRootFolder(), NodeKind::PluginInstance,
                                                            pluginIdentifier));
    if (! file.existsAsFile())
        return false;

    auto root = juce::ValueTree::fromXml (file.loadFileAsString());
    if (! root.isValid() || ! root.hasType (presetRootTag) || root.getNumChildren() == 0)
    {
        juce::Logger::writeToLog ("ProjectController::applyDefaultPresetToLoadedPlugin: corrupt preset file: "
                                  + file.getFullPathName());
        return false;
    }

    ProjectState::migrateLegacyParams (root);
    ProjectState::migrateRetiredSaturationNodes (root);
    ProjectState::addMissingCurveLfoParams (root);
    ProjectState::addMissingAudioSwitchParams (root);
    ProjectState::addMissingMidiOutputParams (root);
    ProjectState::addMissingPianoInputParams (root);
    ProjectState::addMissingSamplerParams (root);
    ProjectState::migrateMeterParams (root);
    ProjectState::dropDeadGroupMirrors (root);
    ProjectState::addMissingScaleFitParts (root);
    ProjectState::addMissingPianoRollParts (root);

    presetOut = ProjectState::nodeDescriptorFromValueTree (root.getChild (0));

    auto* live = graphModel.getLiveProcessor (id);
    if (live == nullptr)
        return false;

    // State blob, then buses, then param mirror.
    if (presetOut.pluginState.getSize() > 0)
        live->setStateInformation (presetOut.pluginState.getData(), (int) presetOut.pluginState.getSize());

    for (const auto& bus : presetOut.pluginInputBuses)
        if (bus.enabled && ! setPluginBusEnabled (id, bus.busIndex, true))
            juce::Logger::writeToLog ("ProjectController::applyDefaultPresetToLoadedPlugin: failed to re-enable bus "
                                      + juce::String (bus.busIndex) + " on node " + juce::String (id));

    for (const auto& p : presetOut.params)
    {
        graphModel.setParamExposed (id, p.id, p.exposed);
        if (auto* liveParam = live->getParameters()[(int) p.id])
            graphModel.setParam (id, p.id, liveParam->getValue());
    }

    return true;
}

bool ProjectController::renamePresetFile (const juce::File& presetFile, const juce::String& newName)
{
    const auto trimmed = newName.trim();
    if (trimmed.isEmpty() || ! presetFile.existsAsFile())
        return false;

    auto root = juce::ValueTree::fromXml (presetFile.loadFileAsString());
    if (! root.isValid())
        return false;

    root.setProperty (presetNameProperty, trimmed, nullptr);
    return presetFile.replaceWithText (root.toXmlString());
}

bool ProjectController::deletePresetFile (const juce::File& presetFile)
{
    return presetFile.existsAsFile() && presetFile.deleteFile();
}

ProjectController::PresetSaveResult ProjectController::saveGroupAsPreset (NodeId groupId, juce::File presetsRoot)
{
    PresetSaveResult result;

    const auto* groupDesc = graphModel.getNodeDescriptor (groupId);
    if (groupDesc == nullptr || groupDesc->kind != NodeKind::Group)
    {
        result.error = "not a Group node: " + juce::String (groupId);
        return result;
    }

    // 1. Collect the captured set.
    std::unordered_set<NodeId> captured { groupId };
    collectGroupMembers (graphModel, groupId, captured);

    const auto groupFolder = presetGroupFolder (presetsRoot, NodeKind::Group, {});
    // Same naming rule as saveNodeAsPreset().
    const auto groupName = groupDesc->name.trim();
    const auto displayName = groupName.isNotEmpty() ? nextAvailablePresetName (groupFolder, groupName)
                                                     : nextAvailablePresetName (groupFolder);
    const auto file = uniquePresetFile (groupFolder, displayName);

    juce::ValueTree root { groupPresetRootTag };
    root.setProperty (presetNameProperty, displayName, nullptr);
    root.setProperty (groupPresetTopNodeIdProperty, static_cast<int64_t> (groupId), nullptr);

    // 2. Snapshot nodes, keeping ids and positions.
    for (const auto nodeId : captured)
    {
        const auto* desc = graphModel.getNodeDescriptor (nodeId);
        if (desc == nullptr)
            continue;

        NodeDescriptor snapshot = *desc;
        if (snapshot.kind == NodeKind::PluginInstance)
            if (auto* live = graphModel.getLiveProcessor (nodeId))
            {
                juce::MemoryBlock state;
                live->getStateInformation (state);
                snapshot.pluginState = state;
            }

        // Strip the top node's flags pointing outside
        // the capture. They'd be stuck "exposed" forever.
        if (nodeId == groupId)
            for (auto& param : snapshot.params)
                param.exposedToGroup = false;

        root.appendChild (ProjectState::nodeDescriptorToValueTree (snapshot), nullptr);
    }

    // 3. Keep edges with BOTH ends captured.
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (captured.count (edge.fromNode) != 0 && captured.count (edge.toNode) != 0)
            root.appendChild (ProjectState::edgeToValueTree (edge), nullptr);

    // 4. Write the file.
    if (! file.replaceWithText (root.toXmlString()))
    {
        result.error = "failed to write preset file (disk full or permissions?)";
        return result;
    }

    result.ok = true;
    result.name = displayName;
    result.path = file.getFullPathName();
    return result;
}

NodeId ProjectController::createGroupFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                                  NodeId parentGroupId, double sampleRate, int blockSize)
{
    auto root = juce::ValueTree::fromXml (presetFile.loadFileAsString());
    if (! root.isValid() || ! root.hasType (groupPresetRootTag) || root.getNumChildren() == 0)
    {
        juce::Logger::writeToLog ("ProjectController::createGroupFromPreset: missing or corrupt preset file: "
                                  + presetFile.getFullPathName());
        return invalidNodeId;
    }

    // Before id remap, so mirrors still match.
    ProjectState::migrateLegacyParams (root);
    ProjectState::migrateRetiredSaturationNodes (root);
    ProjectState::addMissingCurveLfoParams (root);
    ProjectState::addMissingAudioSwitchParams (root);
    ProjectState::addMissingMidiOutputParams (root);
    ProjectState::addMissingPianoInputParams (root);
    ProjectState::addMissingSamplerParams (root);
    ProjectState::migrateMeterParams (root);
    ProjectState::dropDeadGroupMirrors (root);
    ProjectState::addMissingScaleFitParts (root);
    ProjectState::addMissingPianoRollParts (root);

    const auto topOldId = static_cast<NodeId> (static_cast<int64_t> (root.getProperty (groupPresetTopNodeIdProperty, 0)));
    if (topOldId == invalidNodeId)
    {
        juce::Logger::writeToLog ("ProjectController::createGroupFromPreset: preset file missing its top node id: "
                                  + presetFile.getFullPathName());
        return invalidNodeId;
    }

    std::vector<juce::ValueTree> nodeChildren;
    std::vector<juce::ValueTree> edgeChildren;
    for (const auto child : root)
    {
        if (child.hasType ("Node"))
            nodeChildren.push_back (child);
        else if (child.hasType ("Edge"))
            edgeChildren.push_back (child);
    }

    // One translation delta, so layout survives.
    std::optional<juce::Point<float>> topOldPosition;
    for (const auto& child : nodeChildren)
    {
        if (static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id", 0))) == topOldId)
        {
            topOldPosition = ProjectState::nodeDescriptorFromValueTree (child).canvasPosition;
            break;
        }
    }

    if (! topOldPosition.has_value())
    {
        juce::Logger::writeToLog ("ProjectController::createGroupFromPreset: top node id not found among the "
                                  "preset's own captured nodes: " + presetFile.getFullPathName());
        return invalidNodeId;
    }

    const auto idMap = restoreCapturedNodes (nodeChildren, edgeChildren, { topOldId }, position - *topOldPosition,
                                             parentGroupId, presetFile.getFullPathName(), sampleRate, blockSize);
    return idMap.at (topOldId);
}

} // namespace loom
