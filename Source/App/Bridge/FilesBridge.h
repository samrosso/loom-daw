#pragma once

#include "BridgeModule.h"
#include "../FileBrowserListing.h"
#include "../PresetListing.h"
#include "../ProjectFileContents.h"

#include <atomic>
#include <memory>

namespace loom
{

/*  The Files tab and what it drops on the canvas:
    folders, search, preview, samples, favorites, presets, imports.
    Slow reads run on its own two-thread pool. */
class FilesBridge final : public BridgeModule
{
public:
    explicit FilesBridge (BridgeContext& context);
    ~FilesBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // --- File folders, browser and preview ---
    juce::var handleGetFileFolders() const;
    juce::var handleSetFileFolders (const juce::Array<juce::var>& args);
    void handleBrowseFileFolder (std::function<void (juce::var)> complete);

    // One folder's subfolders and audio files.
    // Empty path lists the configured folders as virtual root.
    // Synchronous: one directory read is cheap.
    juce::var handleListFileFolder (const juce::Array<juce::var>& args) const;

    // Plays path from optional startSeconds. The held file only seeks.
    // Never touches the graph or undo history.
    juce::var handlePreviewSample (const juce::Array<juce::var>& args);
    juce::var handleStopPreviewSample();

    // Loads an already-picked path through the controller.
    juce::var handleLoadSampleAtPath (const juce::Array<juce::var>& args);

    // Windowed waveform peaks. Synchronous, one read is cheap.
    // Contract: ProjectController::getSampleWaveformWindow.
    juce::var handleGetSampleWaveformWindow (const juce::Array<juce::var>& args);

    // Stars or unstars a file or folder by path.
    juce::var handleSetFileFavorite (const juce::Array<juce::var>& args);

    // --- Node presets: a per-machine library ---
    // Auto-named. The app has no blocking name prompt.
    juce::var handleSavePreset (const juce::Array<juce::var>& args);

    // Saves the fixed-name "default" preset, overwriting.
    juce::var handleMakeDefaultPreset (const juce::Array<juce::var>& args);

    // One group's presets: a built-in kind or a plugin id.
    juce::var handleListPresets (const juce::Array<juce::var>& args) const;
    juce::var handleRenamePreset (const juce::Array<juce::var>& args);
    juce::var handleDeletePreset (const juce::Array<juce::var>& args);

    // list: [{ name, path, points }]. save: { ok, name, path }.
    // delete: bool.
    juce::var handleListCurvePresets() const;
    juce::var handleSaveCurvePreset (const juce::Array<juce::var>& args);
    juce::var handleDeleteCurvePreset (const juce::Array<juce::var>& args);

    // Node plus preset state as one undo step.
    // The file carries its own kind and plugin id.
    juce::var handleAddNodeFromPreset (const juce::Array<juce::var>& args);

    // --- Group presets, with their own root tag ---
    juce::var handleSaveGroupPreset (const juce::Array<juce::var>& args);

    // Restores a captured group as one undo step.
    // Replies with a GraphDelta plus groupId.
    juce::var handleAddGroupFromPreset (const juce::Array<juce::var>& args);

    // One drop gesture each, replying with a GraphDelta.
    juce::var handleAddPianoRollFromMidi (const juce::Array<juce::var>& args);
    juce::var handleImportProjectNodes (const juce::Array<juce::var>& args);

    // Outside drops arrive as bytes with no path.
    // JS sends `(fileName, base64)`. Written under %TEMP%/Loom/DroppedMidi.
    // Returns that path, or "" on bad input.
    juce::var handleStageDroppedMidi (const juce::Array<juce::var>& args);

    // Both run on fileBrowserPool, completing on the message thread.
    // A newer search cancels the older, which still completes.
    void handleSearchFiles (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleListProjectContents (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Native chooser then load. The path never crosses the bridge.
    void handleLoadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Several files fill pads upward. Resolves a NodePatch with `skipped`.
    // false when cancelled or nothing loaded.
    void handleChooseDrumPadSample (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Preview player state for the Files tab strip.
    void pushSamplePreviewEvent();

    // The file ctx.samplePreviewPlayer holds.
    juce::String samplePreviewPath;
    juce::Time samplePreviewModified;

    // Separate chooser, so browses can't clobber each other.
    std::unique_ptr<juce::FileChooser> sampleFileChooser;

    // Same reason.
    std::unique_ptr<juce::FileChooser> fileFolderChooser;

    // Decodes for previewSample. Separate from ProjectController's.
    juce::AudioFormatManager sampleFormatManager;

    // Current search number. Shared so jobs never read `this`.
    std::shared_ptr<std::atomic<juce::uint64>> fileSearchGeneration = std::make_shared<std::atomic<juce::uint64>> (0);

    // Completions check this, so late jobs drop their result.
    std::shared_ptr<bool> lifetime = std::make_shared<bool> (true);

    // Two threads so a search can't block a project parse.
    // Keep last: destroyed first, waiting for both jobs.
    juce::ThreadPool fileBrowserPool { 2 };

    JUCE_DECLARE_NON_COPYABLE (FilesBridge)
};

} // namespace loom
