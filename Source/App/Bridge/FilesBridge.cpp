#include "FilesBridge.h"
#include "BridgeArgs.h"
#include "../MidiFileIO.h"
#include "../../Nodes/NodeTraitsSupport.h"

namespace loom
{

using namespace bridge;

namespace
{
    juce::String fileBrowserKindName (FileBrowserKind kind)
    {
        switch (kind)
        {
            case FileBrowserKind::Folder:  return "folder";
            case FileBrowserKind::Audio:   return "audio";
            case FileBrowserKind::Midi:    return "midi";
            case FileBrowserKind::Project: return "project";
            case FileBrowserKind::Preset:  return "preset";
        }

        return "folder";
    }

    juce::var fileBrowserEntryToVar (const FileBrowserEntry& e, const juce::StringArray& favoritePaths)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("name", e.name);
        obj->setProperty ("path", e.path);
        obj->setProperty ("isDirectory", e.isDirectory);
        obj->setProperty ("kind", fileBrowserKindName (e.kind));
        obj->setProperty ("isFavorite", favoritePaths.contains (e.path));

        if (e.kind == FileBrowserKind::Preset)
            obj->setProperty ("presetIsGroup", presetFileIsGroup (juce::File (e.path)));

        return juce::var (obj);
    }

    // Enough for any search worth reading, small enough to stay smooth when
    // a single letter matches half a sample library.
    constexpr int maxFileSearchResults = 500;
}

namespace
{
    // Group presets: listPresetsInGroup() (PresetListing.cpp) hardcodes its
    // root-tag check to "LoomPreset". A group preset's root tag is the
    // distinct "LoomGroupPreset" (ProjectController::saveGroupAsPreset), so
    // it would silently list nothing for the Group bucket. Rather than
    // parameterize that tag in PresetListing.h (shared by every other kind,
    // and by PresetListingTests.cpp's own literal), this is a local minimal
    // re-implementation scoped to this one bridge call: same extension
    // filter, same sort-by-name-case-insensitive, just the other tag.
    std::vector<PresetEntry> listGroupPresetsInGroup (const juce::File& groupFolder)
    {
        std::vector<PresetEntry> entries;
        if (! groupFolder.isDirectory())
            return entries;

        for (const auto& child : juce::RangedDirectoryIterator (groupFolder, false, "*.loompreset", juce::File::findFiles))
        {
            const auto file = child.getFile();
            auto root = juce::ValueTree::fromXml (file.loadFileAsString());
            if (! root.isValid() || ! root.hasType ("LoomGroupPreset"))
                continue;

            entries.push_back ({ root.getProperty ("name").toString(), file.getFullPathName() });
        }

        std::sort (entries.begin(), entries.end(), [] (const PresetEntry& a, const PresetEntry& b)
        {
            return a.name.compareIgnoreCase (b.name) < 0;
        });
        return entries;
    }
}

FilesBridge::FilesBridge (BridgeContext& context)
    : BridgeModule (context)
{
    // No catalogue to build: the browser lists a folder on demand
    // (handleListFileFolder). Still needs its own decoder for previewSample.
    sampleFormatManager.registerBasicFormats();
}

FilesBridge::~FilesBridge()
{
    // Stops a running file search so fileBrowserPool's destructor needn't
    // wait out a walk of a whole sample library.
    ++*fileSearchGeneration;
}

void FilesBridge::tick (BridgeTick& tick)
{
    pushSamplePreviewEvent();
    tick.mark ("samplePreview");
}

void FilesBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getFileFolders", this, &FilesBridge::handleGetFileFolders);
    r.add ("setFileFolders", this, &FilesBridge::handleSetFileFolders);
    r.add ("browseFileFolder", this, &FilesBridge::handleBrowseFileFolder);
    r.add ("listFileFolder", this, &FilesBridge::handleListFileFolder);
    r.add ("previewSample", this, &FilesBridge::handlePreviewSample);
    r.add ("stopPreviewSample", this, &FilesBridge::handleStopPreviewSample);
    r.add ("loadSampleAtPath", this, &FilesBridge::handleLoadSampleAtPath);
    r.add ("getSampleWaveformWindow", this, &FilesBridge::handleGetSampleWaveformWindow);
    r.add ("setFileFavorite", this, &FilesBridge::handleSetFileFavorite);
    r.add ("savePreset", this, &FilesBridge::handleSavePreset);
    r.add ("makeDefaultPreset", this, &FilesBridge::handleMakeDefaultPreset);
    r.add ("listPresets", this, &FilesBridge::handleListPresets);
    r.add ("renamePreset", this, &FilesBridge::handleRenamePreset);
    r.add ("deletePreset", this, &FilesBridge::handleDeletePreset);
    r.add ("listCurvePresets", this, &FilesBridge::handleListCurvePresets);
    r.add ("saveCurvePreset", this, &FilesBridge::handleSaveCurvePreset);
    r.add ("deleteCurvePreset", this, &FilesBridge::handleDeleteCurvePreset);
    r.add ("addNodeFromPreset", this, &FilesBridge::handleAddNodeFromPreset);
    r.add ("saveGroupPreset", this, &FilesBridge::handleSaveGroupPreset);
    r.add ("addPianoRollFromMidi", this, &FilesBridge::handleAddPianoRollFromMidi);
    r.add ("importProjectNodes", this, &FilesBridge::handleImportProjectNodes);
    r.add ("stageDroppedMidi", this, &FilesBridge::handleStageDroppedMidi);
    r.add ("searchFiles", this, &FilesBridge::handleSearchFiles);
    r.add ("listProjectContents", this, &FilesBridge::handleListProjectContents);
    r.add ("addGroupFromPreset", this, &FilesBridge::handleAddGroupFromPreset);
    r.add ("loadSample", this, &FilesBridge::handleLoadSample);
    r.add ("chooseDrumPadSample", this, &FilesBridge::handleChooseDrumPadSample);
}

juce::var FilesBridge::handleGetFileFolders() const
{
    juce::Array<juce::var> folders;
    for (const auto& folder : appSettings.getFileFolders())
        folders.add (folder);
    return juce::var (folders);
}

juce::var FilesBridge::handleSetFileFolders (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    juce::StringArray folders;
    if (const auto* foldersArray = args[0].getArray())
        for (const auto& f : *foldersArray)
            folders.add (f.toString());

    appSettings.setFileFolders (folders);
    return juce::var (true);
}

void FilesBridge::handleBrowseFileFolder (std::function<void (juce::var)> complete)
{
    fileFolderChooser = std::make_unique<juce::FileChooser> ("Choose a folder...");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;

    fileFolderChooser->launchAsync (chooserFlags, [complete] (const juce::FileChooser& fc)
    {
        const auto folder = fc.getResult();
        complete (folder.isDirectory() ? juce::var (folder.getFullPathName()) : juce::var());
    });
}

juce::var FilesBridge::handleListFileFolder (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 1))
        return juce::var (juce::Array<juce::var>());

    const auto path = args[0].toString();
    const auto filter = args.size() > 1 && static_cast<bool> (args[1]) ? FileBrowserFilter::AudioOnly
                                                                       : FileBrowserFilter::Usable;
    const auto favoritePaths = appSettings.getFavoriteFilePaths();

    std::vector<FileBrowserEntry> entries;
    if (path == favoritesFolderPath)
        entries = listFavoriteEntries (favoritePaths, filter);
    else if (path.isEmpty())
        entries = listConfiguredRoots (appSettings.getFileFolders());
    else
        entries = listFolderContents (juce::File (path), filter);

    juce::Array<juce::var> result;

    // The virtual "Favorites" folder itself always sorts first at the
    // browser's root, ahead of every real configured folder regardless of
    // alphabetical order — and only shown once there's actually something
    // starred to put in it.
    if (path.isEmpty() && ! favoritePaths.isEmpty())
    {
        auto* favObj = new juce::DynamicObject();
        favObj->setProperty ("name", "Favorites");
        favObj->setProperty ("path", favoritesFolderPath);
        favObj->setProperty ("isDirectory", true);
        favObj->setProperty ("kind", "folder");
        favObj->setProperty ("isFavorite", false);
        favObj->setProperty ("isFavoritesFolder", true);
        result.add (juce::var (favObj));
    }

    // The "Records" folder is always pinned at the root, right after
    // Favorites: every Recorder/Mixer take, Resampler session and AudioLoop
    // slice lands in recordingsFolderForCurrentProject(), so this is the one
    // place to find them all. Unlike Favorites it is a real directory path,
    // re-derived per call so it follows the current project's save location,
    // and browsed via plain listFolderContents. Shown even before the
    // first recording creates it on disk; a missing folder lists as empty.
    const auto recordsPath = path.isEmpty() ? controller.recordingsFolderForCurrentProject().getFullPathName()
                                            : juce::String();
    if (path.isEmpty())
    {
        auto* recObj = new juce::DynamicObject();
        recObj->setProperty ("name", "Records");
        recObj->setProperty ("path", recordsPath);
        recObj->setProperty ("isDirectory", true);
        recObj->setProperty ("kind", "folder");
        recObj->setProperty ("isFavorite", favoritePaths.contains (recordsPath));
        recObj->setProperty ("isRecordsFolder", true);
        result.add (juce::var (recObj));
    }

    for (const auto& e : entries)
    {
        // A configured folder that IS the Records folder would otherwise
        // show twice at the root, with a duplicate path the UI keys rows by.
        if (path.isEmpty() && e.path == recordsPath)
            continue;

        result.add (fileBrowserEntryToVar (e, favoritePaths));
    }
    return juce::var (result);
}

juce::var FilesBridge::handlePreviewSample (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto path = args[0].toString();
    const auto startSeconds = args.size() > 1 ? static_cast<double> (args[1]) : 0.0;

    const juce::File file (path);
    if (! file.existsAsFile())
        return juce::var (false);

    // A click along the preview strip's waveform lands here every time, so
    // the file already in the player is not decoded again. The modification
    // time catches a take recorded over the same path.
    const auto modified = file.getLastModificationTime();
    if (path == samplePreviewPath && modified == samplePreviewModified)
    {
        ctx.samplePreviewPlayer.seek (startSeconds);
        return juce::var (true);
    }

    std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
    if (reader == nullptr)
        return juce::var (false);

    const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
    const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                        std::numeric_limits<int>::max()));

    juce::AudioBuffer<float> buffer (numChannels, numSamples);
    reader->read (&buffer, 0, numSamples, 0, true, true);
    ctx.samplePreviewPlayer.loadAndPlay (std::move (buffer), reader->sampleRate, startSeconds);

    samplePreviewPath = path;
    samplePreviewModified = modified;

    return juce::var (true);
}

juce::var FilesBridge::handleStopPreviewSample()
{
    ctx.samplePreviewPlayer.stop();
    return juce::var (true);
}

juce::var FilesBridge::handleLoadSampleAtPath (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const juce::File file (args[1].toString());

    if (! file.existsAsFile())
        return juce::var (false);

    const bool joinNodeAdd = args.size() > 2 && static_cast<bool> (args[2]);
    const auto before = snapshotGraphTopology();
    if (! controller.loadSample (nodeId, file, joinNodeAdd))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var FilesBridge::handleGetSampleWaveformWindow (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (false);

    const auto path = args[0].toString();
    const auto startSeconds = static_cast<double> (args[1]);
    const auto endSeconds = static_cast<double> (args[2]);
    const auto buckets = static_cast<int> (args[3]);

    const auto waveform = controller.getSampleWaveformWindow (path, startSeconds, endSeconds, buckets);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", waveform.ok);
    obj->setProperty ("durationSeconds", waveform.durationSeconds);
    obj->setProperty ("windowStartSeconds", waveform.windowStartSeconds);
    obj->setProperty ("windowEndSeconds", waveform.windowEndSeconds);

    juce::Array<juce::var> minPeaks;
    juce::Array<juce::var> maxPeaks;
    for (auto v : waveform.minPeaks) minPeaks.add (juce::var (static_cast<double> (v)));
    for (auto v : waveform.maxPeaks) maxPeaks.add (juce::var (static_cast<double> (v)));
    obj->setProperty ("minPeaks", minPeaks);
    obj->setProperty ("maxPeaks", maxPeaks);

    return juce::var (obj);
}

juce::var FilesBridge::handleSetFileFavorite (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    appSettings.setFileFavorite (args[0].toString(), static_cast<bool> (args[1]));
    return juce::var (true);
}

juce::var FilesBridge::handleSavePreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto result = controller.saveNodeAsPreset (nodeId);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    obj->setProperty ("name", result.name);
    obj->setProperty ("path", result.path);
    obj->setProperty ("error", result.error);
    return juce::var (obj);
}

// Right-click "Make Default Preset": saves the node's current state as the
// fixed-name "default" preset for its kind (or, for a plugin, that exact
// plugin), overwriting any previous one. See
// ProjectController::saveNodeAsPreset's forcedName path. Every later fresh
// node of that kind is materialized from it (handleAddNode ->
// addNodeWithDefaultPreset, or finishInstantiatePlugin for a plugin). Same
// {ok,name,path,error} shape as handleSavePreset above.
juce::var FilesBridge::handleMakeDefaultPreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto result = controller.saveNodeAsPreset (nodeId, presetsRootFolder(), "default");

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    obj->setProperty ("name", result.name);
    obj->setProperty ("path", result.path);
    obj->setProperty ("error", result.error);
    return juce::var (obj);
}

juce::var FilesBridge::handleListPresets (const juce::Array<juce::var>& args) const
{
    if (! hasArgs (args, 2))
        return juce::var (juce::Array<juce::var>());

    const auto groupKey = args[0].toString();
    const bool isPlugin = static_cast<bool> (args[1]);

    juce::Array<juce::var> result;

    // Node grouping: group presets bypass nodeKindFromString entirely
    // (deliberately no "group" case there) rather than gaining a
    // creation-capable case just for this lookup.
    if (! isPlugin && groupKey == "group")
    {
        for (const auto& entry : listGroupPresetsInGroup (presetGroupFolder (presetsRootFolder(), NodeKind::Group, {})))
        {
            auto* obj = new juce::DynamicObject();
            obj->setProperty ("name", entry.name);
            obj->setProperty ("path", entry.path);
            result.add (juce::var (obj));
        }
        return juce::var (result);
    }

    juce::File groupFolder;
    if (isPlugin)
    {
        groupFolder = presetGroupFolder (presetsRootFolder(), NodeKind::PluginInstance, groupKey);
    }
    else
    {
        const auto kind = nodeKindFromString (groupKey);
        if (! kind.has_value())
            return juce::var (juce::Array<juce::var>());
        groupFolder = presetGroupFolder (presetsRootFolder(), *kind, {});
    }

    for (const auto& entry : listPresetsInGroup (groupFolder))
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("name", entry.name);
        obj->setProperty ("path", entry.path);
        result.add (juce::var (obj));
    }
    return juce::var (result);
}

juce::var FilesBridge::handleRenamePreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    return juce::var (controller.renamePresetFile (juce::File (args[0].toString()), args[1].toString()));
}

juce::var FilesBridge::handleDeletePreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    return juce::var (controller.deletePresetFile (juce::File (args[0].toString())));
}

juce::var FilesBridge::handleListCurvePresets() const
{
    juce::Array<juce::var> result;
    for (const auto& entry : listCurvePresets (curvePresetsFolder (presetsRootFolder())))
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("name", entry.name);
        obj->setProperty ("path", entry.path);
        obj->setProperty ("points", curvePointsToVar (entry.points));
        result.add (juce::var (obj));
    }
    return juce::var (result);
}

juce::var FilesBridge::handleSaveCurvePreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto name = args[0].toString().trim();
    const auto file = saveCurvePreset (curvePresetsFolder (presetsRootFolder()), name, curvePointsFromVar (args[1]));

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", file != juce::File());
    obj->setProperty ("name", name);
    obj->setProperty ("path", file.getFullPathName());
    return juce::var (obj);
}

juce::var FilesBridge::handleDeleteCurvePreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    return juce::var (deleteCurvePreset (curvePresetsFolder (presetsRootFolder()), juce::File (args[0].toString())));
}

juce::var FilesBridge::handleAddNodeFromPreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (0);

    const juce::File presetFile (args[0].toString());
    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    // Same delta-plus-newNodeId shape as handleAddNode (see its comment), so
    // a preset drop skips the full getGraphState() refetch too. Bare `0` on
    // failure, same as before.
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto before = snapshotGraphTopology();
    const auto newId = controller.createNodeFromPreset (presetFile, position, parentGroupId, sampleRate, blockSize);
    if (newId == invalidNodeId)
        return juce::var (0);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (newId));
    return delta;
}

juce::var FilesBridge::handleSaveGroupPreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto result = controller.saveGroupAsPreset (nodeId);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    obj->setProperty ("name", result.name);
    obj->setProperty ("path", result.path);
    obj->setProperty ("error", result.error);
    return juce::var (obj);
}

// Same GraphDelta-plus-groupId shape handleCreateGroup uses (see its
// comment). graphDeltaToVar's diff is generic in node/edge count, so an
// N-node/M-edge group restore needs no bespoke patch-building beyond what
// handleCreateGroup's fixed 3-node case established.
juce::var FilesBridge::handleAddGroupFromPreset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var();

    const juce::File presetFile (args[0].toString());
    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto before = snapshotGraphTopology();
    const auto groupId = controller.createGroupFromPreset (presetFile, position, parentGroupId, sampleRate, blockSize);
    if (groupId == invalidNodeId)
        return juce::var();

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("groupId", static_cast<int64_t> (groupId));
    return delta;
}

juce::var FilesBridge::handleAddPianoRollFromMidi (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (0);

    const juce::File file (args[0].toString());
    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[1])),
                                        static_cast<float> (static_cast<double> (args[2])) };
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[3]));

    const auto before = snapshotGraphTopology();
    const auto newId = controller.createPianoRollFromMidi (file, position, parentGroupId);
    if (newId == invalidNodeId)
        return juce::var (0);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (newId));
    return delta;
}

juce::var FilesBridge::handleStageDroppedMidi (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (juce::String());

    // A dragged-out pattern can carry any name, or none. Keep only a legal
    // base name and force a MIDI extension.
    auto baseName = juce::File::createLegalFileName (
        juce::File (args[0].toString()).getFileNameWithoutExtension()).trim();
    if (baseName.isEmpty())
        baseName = "Dropped MIDI";

    juce::MemoryOutputStream bytes;
    if (! juce::Base64::convertFromBase64 (bytes, args[1].toString()))
        return juce::var (juce::String());

    // An SMF opens with "MThd". Rejects anything else before it hits disk.
    constexpr size_t maxDroppedMidiBytes = 16 * 1024 * 1024;
    if (bytes.getDataSize() < 14 || bytes.getDataSize() > maxDroppedMidiBytes
        || std::memcmp (bytes.getData(), "MThd", 4) != 0)
        return juce::var (juce::String());

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("Loom").getChildFile ("DroppedMidi");
    if (! dir.createDirectory())
        return juce::var (juce::String());

    // Same name twice in a row (Phoscyon reuses its export name) just
    // overwrites: the previous drop is already parsed into a node.
    const auto file = dir.getChildFile (baseName + ".mid");
    if (! file.replaceWithData (bytes.getData(), bytes.getDataSize()))
        return juce::var (juce::String());

    return juce::var (file.getFullPathName());
}

juce::var FilesBridge::handleImportProjectNodes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 5))
        return juce::var();

    const juce::File projectFile (args[0].toString());

    std::vector<NodeId> sourceIds;
    if (const auto* idsArray = args[1].getArray())
        for (const auto& idVar : *idsArray)
            sourceIds.push_back (static_cast<NodeId> (static_cast<int64_t> (idVar)));

    const juce::Point<float> position { static_cast<float> (static_cast<double> (args[2])),
                                        static_cast<float> (static_cast<double> (args[3])) };
    const auto parentGroupId = static_cast<NodeId> (static_cast<int64_t> (args[4]));

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const auto before = snapshotGraphTopology();
    const auto newIds = controller.importNodesFromProject (projectFile, sourceIds, position, parentGroupId,
                                                           sampleRate, blockSize);
    if (newIds.empty())
        return juce::var();

    // Same delta-plus-newNodeIds shape as handleDuplicateNodes.
    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
    {
        juce::var newNodeIds { juce::Array<juce::var>{} };
        for (const auto newId : newIds)
            newNodeIds.append (juce::var (static_cast<int64_t> (newId)));
        obj->setProperty ("newNodeIds", newNodeIds);
    }
    return delta;
}

void FilesBridge::handleSearchFiles (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    const auto generation = ++*fileSearchGeneration;

    const auto makeResult = [] (const juce::var& entries, bool truncated, bool cancelled)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("entries", entries);
        obj->setProperty ("truncated", truncated);
        obj->setProperty ("cancelled", cancelled);
        return juce::var (obj);
    };

    if (! hasArgs (args, 1))
    {
        complete (makeResult (juce::var (juce::Array<juce::var>()), false, false));
        return;
    }

    auto roots = appSettings.getFileFolders();
    roots.addIfNotAlreadyThere (controller.recordingsFolderForCurrentProject().getFullPathName());

    fileBrowserPool.addJob ([query = args[0].toString(), roots, generation, makeResult, complete,
                             current = fileSearchGeneration, alive = std::weak_ptr<bool> (lifetime), self = this]
    {
        auto result = searchFolders (roots, query, maxFileSearchResults,
                                     [&current, generation] { return current->load() != generation; });

        juce::MessageManager::callAsync ([result = std::move (result), makeResult, complete, alive, self]
        {
            if (alive.expired())
                return;

            // Built here, not on the worker: appSettings is message-thread only.
            const auto favoritePaths = self->appSettings.getFavoriteFilePaths();
            juce::Array<juce::var> entries;
            for (const auto& e : result.entries)
                entries.add (fileBrowserEntryToVar (e, favoritePaths));

            complete (makeResult (juce::var (entries), result.truncated, result.cancelled));
        });
    });
}

void FilesBridge::handleListProjectContents (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 1))
    {
        complete (juce::var());
        return;
    }

    fileBrowserPool.addJob ([file = juce::File (args[0].toString()), complete,
                             alive = std::weak_ptr<bool> (lifetime), self = this]
    {
        auto items = readProjectContents (file);

        juce::MessageManager::callAsync ([items = std::move (items), complete, alive, self]
        {
            if (alive.expired())
                return;

            if (! items.has_value())
            {
                complete (juce::var());
                return;
            }

            juce::Array<juce::var> result;
            for (const auto& item : *items)
            {
                auto* obj = new juce::DynamicObject();
                obj->setProperty ("id", static_cast<int64_t> (item.id));
                obj->setProperty ("parentGroupId", static_cast<int64_t> (item.parentGroupId));
                obj->setProperty ("kind", item.kind);
                obj->setProperty ("name", item.name);
                obj->setProperty ("pluginName", item.pluginName);
                result.add (juce::var (obj));
            }

            complete (juce::var (result));
        });
    });
}

void FilesBridge::pushSamplePreviewEvent()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("path", samplePreviewPath);
    obj->setProperty ("playing", ctx.samplePreviewPlayer.isPlaying());
    obj->setProperty ("seconds", ctx.samplePreviewPlayer.getPositionSeconds());
    pushEvent ("sample-preview-update", juce::var (obj));
}

void FilesBridge::handleLoadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 1))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    // Open on the currently loaded sample's folder, with that file
    // preselected, rather than the OS default location. Falls back to the
    // folder alone if the file has since moved, and to the default if the
    // folder is gone too.
    juce::File initialLocation;
    if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId);
        desc != nullptr && desc->samplePath.isNotEmpty()
        && juce::File::isAbsolutePath (desc->samplePath))
    {
        const juce::File current (desc->samplePath);
        if (current.existsAsFile())
            initialLocation = current;
        else if (current.getParentDirectory().isDirectory())
            initialLocation = current.getParentDirectory();
    }

    sampleFileChooser = std::make_unique<juce::FileChooser> ("Load a sample...", initialLocation,
                                                              "*.wav;*.aiff;*.aif;*.flac;*.ogg;*.mp3");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;

    sampleFileChooser->launchAsync (chooserFlags, [this, nodeId, complete] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();

        if (! file.existsAsFile())
        {
            complete (juce::var (false));
            return;
        }

        // Node patch, not a bool: only this Sampler's file fields change.
        const auto before = snapshotGraphTopology();
        if (! controller.loadSample (nodeId, file))
        {
            complete (juce::var (false));
            return;
        }
        complete (graphwire::nodePatchToVar (controller, nodeId, before));
    });
}

void FilesBridge::handleChooseDrumPadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 2))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto pad = static_cast<int> (args[1]);

    // Opens on the pad's current file, as handleLoadSample does.
    juce::File initialLocation;
    if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId);
        desc != nullptr && desc->kind == NodeKind::DrumKit && pad >= 0 && pad < kDrumKitPadCount)
    {
        const auto& path = desc->drumPads[(size_t) pad].samplePath;
        if (path.isNotEmpty() && juce::File::isAbsolutePath (path))
        {
            const juce::File current (path);
            initialLocation = current.existsAsFile() ? current : current.getParentDirectory();
        }
    }

    sampleFileChooser = std::make_unique<juce::FileChooser> ("Load samples onto pads...", initialLocation,
                                                              "*.wav;*.aiff;*.aif;*.flac;*.ogg;*.mp3");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems;

    sampleFileChooser->launchAsync (chooserFlags, [this, nodeId, pad, complete] (const juce::FileChooser& fc)
    {
        const auto files = fc.getResults();
        if (files.isEmpty())
        {
            complete (juce::var (false));
            return;
        }

        const auto before = snapshotGraphTopology();
        const auto result = controller.loadDrumPadSamples (nodeId, pad, files);
        if (! result.ok)
        {
            complete (juce::var (false));
            return;
        }

        auto patch = graphwire::nodePatchToVar (controller, nodeId, before);
        if (auto* obj = patch.getDynamicObject())
            obj->setProperty ("skipped", result.skipped);
        complete (patch);
    });
}

} // namespace loom
