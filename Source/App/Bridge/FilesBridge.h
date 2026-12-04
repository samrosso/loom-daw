#pragma once

#include "BridgeModule.h"
#include "../FileBrowserListing.h"
#include "../PresetListing.h"
#include "../ProjectFileContents.h"

#include <atomic>
#include <memory>

namespace loom
{

/*  The sidebar's Files tab and everything it drops onto the canvas: sample
    folders and listing, recursive search, project contents, sample preview,
    sample loading, waveform windows, favorites, node and group presets, and
    MIDI/project imports. The slow reads run on its own two-thread pool. */
class FilesBridge final : public BridgeModule
{
public:
    explicit FilesBridge (BridgeContext& context);
    ~FilesBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // --- File folders + browser/preview (folder-list half mirrors the
    // plugin-folder trio immediately above; the picker itself is real-time
    // on-demand directory listing, not a background sweep — see
    // FileBrowserListing's own class comment). ---
    juce::var handleGetFileFolders() const;
    juce::var handleSetFileFolders (const juce::Array<juce::var>& args);
    void handleBrowseFileFolder (std::function<void (juce::var)> complete);

    // Lists one folder's immediate contents (subfolders + audio files) — or,
    // for an empty `path`, the configured folders themselves as the
    // picker's virtual root. Synchronous: a single directory read is cheap
    // enough not to need a background thread, unlike the plugin scanner's
    // per-file isolated-process gate.
    juce::var handleListFileFolder (const juce::Array<juce::var>& args) const;

    // Decodes `path` and starts it playing via ctx.samplePreviewPlayer, from an
    // optional second `startSeconds` argument - not a ProjectController call,
    // same reasoning AppSettings lives outside ProjectController: this never
    // touches the project graph or undo history. The file the player already
    // holds only seeks.
    juce::var handlePreviewSample (const juce::Array<juce::var>& args);
    juce::var handleStopPreviewSample();

    // The picker-driven counterpart to handleLoadSample below: `path` is
    // already known (the user navigated to and picked it), so this skips
    // the chooser and goes straight to controller.loadSample - the one call
    // in this group that *does* go through ProjectController, since it's
    // the one that actually mutates a node.
    juce::var handleLoadSampleAtPath (const juce::Array<juce::var>& args);

    // Zoom-aware windowed waveform peaks — see ProjectController::
    // getSampleWaveformWindow's own doc comment for the full contract
    // (window clamping, [16,4096] bucket clamp, the audioLoopSampleCache
    // fast path). Synchronous, same rationale handleListFileFolder gives
    // (a single file decode/window read is cheap enough not to need a
    // background thread). Replaces the old fixed-256-bucket
    // handleGetSampleWaveform/handleGetSampleWaveformForPath pair, both
    // deleted — used by both SamplerNode.tsx's visualizer (nodeId-less,
    // called with an explicit path) and AudioLoop's per-clip/per-track
    // waveforms.
    juce::var handleGetSampleWaveformWindow (const juce::Array<juce::var>& args);

    // Favorites: stars/unstars a sample file or sample folder (by full path)
    // for the picker's virtual "Favorites" folder — see AppSettings::
    // setFileFavorite and FileBrowserListing.h's listFavoriteEntries.
    juce::var handleSetFileFavorite (const juce::Array<juce::var>& args);

    // --- Node presets (a global, per-machine library — see
    // Source/App/PresetListing.h and ProjectController::saveNodeAsPreset's
    // own class doc comment) ---
    // Snapshots a node's full current state to a new preset file, auto-
    // named since there's no blocking name-prompt dialog anywhere in this
    // app — see ProjectController::saveNodeAsPreset.
    juce::var handleSavePreset (const juce::Array<juce::var>& args);

    // Right-click "Make Default Preset" — saves the node as the fixed-name
    // "default" preset for its kind/plugin, overwriting any previous one,
    // so every later fresh node of that kind loads from it. See
    // ProjectController::saveNodeAsPreset's forcedName path.
    juce::var handleMakeDefaultPreset (const juce::Array<juce::var>& args);

    // Lists a single group's saved presets — either a built-in NodeKind
    // (resolved via nodeKindFromString, same bridge-boundary string<->enum
    // mapping addNode already uses) or a specific plugin's own catalogue id
    // (isPlugin == true), never the generic "PluginInstance" kind.
    juce::var handleListPresets (const juce::Array<juce::var>& args) const;
    juce::var handleRenamePreset (const juce::Array<juce::var>& args);
    juce::var handleDeletePreset (const juce::Array<juce::var>& args);

    // The curve preset library, see PresetListing.h's "Curve presets".
    // list: [{ name, path, points }]. save (name, points): { ok, name, path }.
    // delete (path): bool.
    juce::var handleListCurvePresets() const;
    juce::var handleSaveCurvePreset (const juce::Array<juce::var>& args);
    juce::var handleDeleteCurvePreset (const juce::Array<juce::var>& args);

    // Atomic: creates a node from a preset file's saved snapshot and
    // applies its captured state as ONE undo step — see
    // ProjectController::createNodeFromPreset. No kind/pluginId argument:
    // the preset file already carries its own kind/pluginIdentifier.
    juce::var handleAddNodeFromPreset (const juce::Array<juce::var>& args);

    // --- Group presets (Source/App/PresetListing.h's Group bucket, a
    // separate "LoomGroupPreset" root tag from the single-node format above
    // — see ProjectController::saveGroupAsPreset's own class doc comment)
    // ---
    // Right-click "Save Group as Preset" on a Group node — see
    // ProjectController::saveGroupAsPreset.
    juce::var handleSaveGroupPreset (const juce::Array<juce::var>& args);

    // Atomic: restores a captured group as a brand-new Group elsewhere, as
    // ONE undo step — see ProjectController::createGroupFromPreset. Same
    // GraphDelta-plus-groupId shape handleCreateGroup/handleCreateEmptyGroup
    // return, generalized from a fixed 3-node case to however many nodes/
    // edges the captured group actually had.
    juce::var handleAddGroupFromPreset (const juce::Array<juce::var>& args);

    // One drop gesture each, both GraphDelta-shaped like a preset drop.
    // Paths come from the listing, see ProjectController's own two methods.
    juce::var handleAddPianoRollFromMidi (const juce::Array<juce::var>& args);
    juce::var handleImportProjectNodes (const juce::Array<juce::var>& args);

    // A MIDI file dragged in from outside the app (Explorer, or a plugin
    // like Phoscyon that drags out a pattern) reaches JS as a File with
    // bytes but no path. JS sends (fileName, base64 bytes); this writes
    // them under %TEMP%/Loom/DroppedMidi and returns that path, or "" on
    // bad input. The caller then feeds the path to addPianoRollFromMidi or
    // importPianoRollMidi like any other file.
    juce::var handleStageDroppedMidi (const juce::Array<juce::var>& args);

    // Both run on fileBrowserPool and complete back on the message thread.
    // A newer search cancels the one before it, which still completes, with
    // `cancelled` set, so no JS promise is left hanging.
    void handleSearchFiles (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleListProjectContents (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Opens a native file chooser for `nodeId` (already known before the
    // chooser opens, unlike handleBrowsePluginFolder's two-step flow) and
    // loads whatever's picked entirely native-side — mirrors
    // handleLoadProject's shape, not handleBrowsePluginFolder's; the file
    // path never crosses the bridge. Completes asynchronously.
    void handleLoadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // A Drum Kit pad's file chooser. Several picked files fill upward from
    // the pad, ProjectController::loadDrumPadSamples. Resolves a NodePatch
    // carrying `skipped`, or false when cancelled or nothing loaded.
    void handleChooseDrumPadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // The preview player's file, playing flag and position, for the Files
    // tab's preview strip. Unchanged ticks cost nothing, see tickBatch.
    void pushSamplePreviewEvent();

    // The file ctx.samplePreviewPlayer holds, as handlePreviewSample last loaded it.
    juce::String samplePreviewPath;
    juce::Time samplePreviewModified;

    // M10 polish: same lifetime rationale as pluginFolderChooser/
    // projectFileChooser above — a separate member so a sample browse can't
    // clobber an in-flight project/plugin-folder browse.
    std::unique_ptr<juce::FileChooser> sampleFileChooser;

    // Same lifetime rationale again — a folder browse (Settings' "Sample
    // folders" section) can't clobber any of the choosers above either.
    std::unique_ptr<juce::FileChooser> fileFolderChooser;

    // sampleFormatManager decodes a file for previewSample the same way
    // ProjectController::sampleFormatManager does for an actual load — a
    // separate instance because this never goes through ProjectController.
    // No catalogue/cache member here at all, unlike availablePlugins above
    // — the Sampler picker lists a folder's contents on demand
    // (handleListFileFolder -> FileBrowserListing.h) rather than
    // maintaining any in-memory state of its own.
    juce::AudioFormatManager sampleFormatManager;

    // Which handleSearchFiles() call is current. Shared so a running job
    // never reads through `this`, ~FilesBridge bumps it to stop one.
    std::shared_ptr<std::atomic<juce::uint64>> fileSearchGeneration = std::make_shared<std::atomic<juce::uint64>> (0);

    // A background job's completion checks this on the message thread,
    // so a job finishing after this module is gone drops its result
    // instead of touching a destroyed object.
    std::shared_ptr<bool> lifetime = std::make_shared<bool> (true);

    // The Files tab's slow reads, a recursive search and a project parse.
    // Two threads so a long search can't hold up unfolding a project. Last
    // in this class on purpose: destroyed first, waiting for both jobs.
    juce::ThreadPool fileBrowserPool { 2 };

    JUCE_DECLARE_NON_COPYABLE (FilesBridge)
};

} // namespace loom
