#pragma once

#include "BridgeModule.h"
#include "../FreezeRenderer.h"
#include "../SongExporter.h"
#include "../../Graph/Render/LoomProcessorGraph.h"

namespace loom
{

/*  Project file handling and offline renders.
    Export and freeze detach the device and own transport. */
class ProjectBridge final : public BridgeModule
{
public:
    explicit ProjectBridge (BridgeContext& context) : BridgeModule (context) {}

    // The renderer outlives this module. Drops a running render.
    ~ProjectBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Opens a .loomproj: double-click, Open dialog or recent.
    // coldStart loads at once. The frontend isn't mounted.
    // Otherwise a dirty project parks the file and asks first.
    // Outcome arrives through project-opened.
    void openProjectFileFromShell (const juce::File& file, bool coldStart);

private:
    // args[0] = `{ format, bitDepth, sampleRate (0 = device),`
    //   `startBeats, endBeats, tailSeconds, normalize, dither }`
    // Save dialog, then offline render.
    // Completes { ok, cancelled, error, path, peakDb, seconds }.
    // Progress arrives on "song-export-progress".
    void handleExportSong (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    // args = `(options, absolutePath)`. No dialog, for the Control API.
    // Overwrites an existing file.
    void handleExportSongToPath (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    // Fills settings from args[0]. Returns the refusal, else empty.
    juce::String songExportSettingsFrom (const juce::Array<juce::var>& args, SongExportSettings& settings);
    static juce::String songExportExtension (const SongExportSettings& settings);
    juce::var handleCancelSongExport();
    void beginSongExport (const SongExportSettings& settings, std::function<void (juce::var)> complete);
    void finishSongExport (const SongExportResult& result, std::function<void (juce::var)> complete);

    // 30Hz tick, while an export runs: { active, progress, phase }.
    void pushSongExportProgressEvent();

    // args = `(nodeId, startBar from 1, bars)`.
    // Completes { ok, cancelled, error }. The frontend then resyncs.
    // Progress arrives on "freeze-progress".
    void handleFreezeNode (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void finishFreeze (const FreezeRenderResult& result, std::function<void (juce::var)> complete);
    juce::var handleCancelFreeze();
    // args = `(nodeId)`. One undo step. Returns bool.
    juce::var handleUnfreezeNode (const juce::Array<juce::var>& args);
    void pushFreezeProgressEvent();

    // Load, resync MIDI mappings, push project-opened.
    bool loadProjectFromShellFile (const juce::File& file);
    bool loadBehindSplash (const juce::String& name, const std::function<bool()>& load);

    // args[0]: accepted. Drops the pending file either way.
    // The path never crosses the bridge.
    juce::var handleResolvePendingProjectOpen (const juce::Array<juce::var>& args);

    // Native chooser, async. No path crosses the bridge.
    // Save writes directly when a file exists.
    // Save As always browses.
    // Load returns false only if no file was taken.
    void handleSaveProject (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleLoadProject (std::function<void (juce::var)> complete);
    // args = `(absolutePath)`. No dialog, for the Control API.
    // Adds .loomproj. False if the folder is missing.
    juce::var handleSaveProjectToPath (const juce::Array<juce::var>& args);

    // Synchronous. Always true, to match save and load.
    juce::var handleNewProject();

    // [{ path, name }], newest first. Missing files are skipped.
    juce::var handleListRecentProjects();
    // args = `(path)`, which must be listed. Returns bool.
    // Then behaves like a shell open.
    juce::var handleOpenRecentProject (const juce::Array<juce::var>& args);
    juce::var handleClearRecentProjects();
    bool saveAndRemember (const juce::File& file);

    // Examples are compiled into Loom.exe.
    // openExample loads one as untitled and returns bool.
    // The frontend asks about unsaved changes first.
    juce::var handleListExamples();
    juce::var handleOpenExample (const juce::Array<juce::var>& args);

    // Counts 30Hz ticks, so no second Timer.
    // Needs autosave on, a project file and dirty state.
    void maybeAutosave();
    int autosaveTicksElapsed = 0;

    std::unique_ptr<juce::FileChooser> projectFileChooser;

    // Waiting on the user's discard answer.
    juce::File pendingShellOpenFile;

    // Song export chooser.
    std::unique_ptr<juce::FileChooser> songExportChooser;

    // Declared after controller, so destroyed before it.
    SongExporter songExporter { controller.getAudioProcessorGraph(), controller.getTransportState(),
                                controller.getModulationRouter() };
    int lastSongExportProgressPermille = -1;
    bool songExportRunning = false;

    // freezeTarget is set for the whole run.
    FreezeRenderer& freezeRenderer { controller.getFreezeRenderer() };
    std::optional<ProjectController::FreezePlan> pendingFreezePlan;
    NodeId freezeTarget = invalidNodeId;
    int lastFreezeProgressPermille = -1;

    JUCE_DECLARE_NON_COPYABLE (ProjectBridge)
};

} // namespace loom
