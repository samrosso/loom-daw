// Node and Group presets: save, load, rename, delete and the default
// preset applied to a freshly loaded plugin.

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

    // Group presets: a distinct root tag from the single-node format above —
    // see saveGroupAsPreset()'s own doc comment in ProjectController.h for
    // why this is a genuinely separate format, not an extension of it.
    constexpr const char* groupPresetRootTag = "LoomGroupPreset";
    // The top captured Group's own OLD (pre-restore) id, stored as a
    // root-level attribute rather than inferred structurally (e.g. "the one
    // captured node whose captured parentGroupId isn't itself in the
    // captured set") — explicit is simpler and more robust than parsing
    // that back out of a hand-editable file, and this is the one piece of
    // information createGroupFromPreset() genuinely can't recover any other
    // way (unlike every other field, which round-trips through the ordinary
    // per-node ValueTree shape).
    constexpr const char* groupPresetTopNodeIdProperty = "topNodeId";

    // Group presets: forward BFS from `groupId` — every node whose
    // parentGroupId is `groupId` is a direct member (this sweeps up a
    // group's own auto-created GroupInput/GroupOutput children too, since
    // their parentGroupId is the group itself, same as an ordinary member's
    // would be); a member that's itself a Group is recursed into so its own
    // children (at any further depth) are captured too, with no
    // boundary-specific code. Populates `captured` in place; the caller adds
    // `groupId` itself.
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

    // Same live-capture precedent duplicateNodeNoTransaction/
    // saveProjectToFile already use — the descriptor's own pluginState is
    // normally stale/empty outside a save/reload, see its own comment.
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
        // "Make Default Preset": a fixed name, overwriting any preset of
        // that name already in this group so re-running it replaces rather
        // than accumulates. The source node's own label is dropped (see the
        // header) so a later fresh node from it isn't stuck showing it.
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
        // Preset name defaults to the node's own current (user-editable)
        // name — falls back to the usual "Preset"/"Preset 2"/... sequence
        // only when the node was never renamed, since there's no per-kind
        // default label available on the C++ side to fall back to (that
        // fallback text is scattered per-component in ui/src/nodes/*.tsx's
        // own NodeTitle calls).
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

    // Overview panel: a restored preset is a brand-new node with no
    // Overview presence of its own — same reasoning duplicateNode() already
    // applies. Cleared here rather than at save time in saveNodeAsPreset()
    // since a hand-authored preset file could still carry these.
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

        // Same "restore the descriptor's own cached param values onto the
        // freshly (re)loaded live plugin" step duplicateNodeNoTransaction's
        // PluginInstance branch already uses — a fresh load reflects the
        // plugin's own defaults, not the preset's captured values, until
        // this runs.
        for (const auto& p : copy.params)
        {
            graphModel.setParamExposed (newId, p.id, p.exposed);
            if (liveCopy != nullptr)
                if (auto* liveParam = liveCopy->getParameters()[(int) p.id])
                    graphModel.setParam (newId, p.id, liveParam->getValue());
        }

        copy = *graphModel.getNodeDescriptor (newId);   // mirror the result, not the raw preset
        copy.pluginState = preset.pluginState;
        copy.name = preset.name;
        copy.parentGroupId = parentGroupId;
        graphModel.setNodeParentGroup (newId, parentGroupId);
    }
    else
    {
        graphModel.addNode (copy);   // already re-applies params/notes/etc. generically from the descriptor

        if (nodeKindHoldsSample (copy.kind) && copy.samplePath.isNotEmpty()
            && ! loadSample (newId, juce::File (copy.samplePath)))
            juce::Logger::writeToLog ("ProjectController::createNodeFromPreset: failed to reload sample for preset "
                                      + presetFile.getFullPathName() + ": " + lastSampleError);

        if (copy.kind == NodeKind::DrumKit)
            pushDrumKitLive (newId);

        // A preset saves the device too; without this the node shows it
        // selected while nothing is open.
        openLiveMidiDevice (newId, copy);

        copy = *graphModel.getNodeDescriptor (newId);
    }

    // One undo step, same single-node commit pattern ProjectController::
    // addNode uses. For the Sampler branch above this is the SECOND write
    // to the tree for `newId` (loadSample() already appended a mid-flight
    // child) — addNode() detaches that one first, so the final descriptor
    // lands as the only child. See ProjectState::detachNodeChildren().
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

    // Same three restore steps createNodeFromPreset()'s PluginInstance
    // branch runs, just against an already-loaded node rather than a
    // freshly minted one: state blob, then enabled buses, then a param
    // mirror read back off the live plugin (post-setStateInformation).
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

    // 1. Collect the captured set - see collectGroupMembers's own comment.
    std::unordered_set<NodeId> captured { groupId };
    collectGroupMembers (graphModel, groupId, captured);

    const auto groupFolder = presetGroupFolder (presetsRoot, NodeKind::Group, {});
    // Same "use the current node name, if any" rule as saveNodeAsPreset()
    // above — see its own comment.
    const auto groupName = groupDesc->name.trim();
    const auto displayName = groupName.isNotEmpty() ? nextAvailablePresetName (groupFolder, groupName)
                                                     : nextAvailablePresetName (groupFolder);
    const auto file = uniquePresetFile (groupFolder, displayName);

    juce::ValueTree root { groupPresetRootTag };
    root.setProperty (presetNameProperty, displayName, nullptr);
    root.setProperty (groupPresetTopNodeIdProperty, static_cast<int64_t> (groupId), nullptr);

    // 2. Snapshot each captured node - same per-node logic saveNodeAsPreset()
    // already has, EXCEPT ids and canvas positions are kept verbatim (see
    // this method's own doc comment in ProjectController.h for why).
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

        // The top captured group's own params may include one whose
        // exposedToGroup points at a mirror on ITS OWN parent — a real
        // outer group that isn't part of this capture (every OTHER
        // captured node's exposedToGroup, if set, necessarily points at a
        // mirror on its own parent, which is also in the captured set, by
        // construction of the BFS above; only the top node's own parent
        // sits outside it). Left verbatim, the restored copy would carry a
        // permanently-stuck "exposed" flag with no real mirror anywhere to
        // un-expose it from — GraphModel::setGroupParamExposed's disable
        // path treats "exposedToGroup set but no matching mirror found" as
        // a should-never-happen case and fails safe (logs, leaves the flag
        // untouched) rather than clearing it. Strip it here instead, same
        // spot saveNodeAsPreset already strips this node's own id/position/
        // parentGroupId for the identical reason: an outward reference to
        // context this preset doesn't capture.
        if (nodeId == groupId)
            for (auto& param : snapshot.params)
                param.exposedToGroup = false;

        root.appendChild (ProjectState::nodeDescriptorToValueTree (snapshot), nullptr);
    }

    // 3. Collect edges - captured iff BOTH endpoints are in the captured
    // set (§ this method's own doc comment: handles the top group's outer
    // boundary and every nested group's own boundary identically, with no
    // boundary-specific logic anywhere). This is also what silently excludes
    // a crossing edge (one endpoint outside the group) from the saved file.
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

    // Before the id remap below, so Group mirrors still match their
    // members' saved ids.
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

    // The single translation delta applied identically to every captured
    // node's canvas position, so their relative layout survives - see this
    // method's own doc comment. Needs the top group's OWN captured position,
    // found by decoding just that one <Node> child ahead of the main pass.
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
