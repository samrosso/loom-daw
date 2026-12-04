#pragma once

#include "BridgeModule.h"
#include "../FreezeRenderer.h"
#include "../SongExporter.h"
#include "../../Graph/Render/LoomProcessorGraph.h"

namespace loom
{

/*  The project file and its offline renders: save, load, new, opening a
    double-clicked .loomproj, autosave, File > Export Song and subgraph
    freeze. An export or a freeze render detaches the audio device and owns
    the transport until it finishes (BridgeContext::offlineRenderActive). */
class ProjectBridge final : public BridgeModule
{
public:
    explicit ProjectBridge (BridgeContext& context) : BridgeModule (context) {}

    // The freeze renderer is the controller's and outlives this module, but
    // its completion callback points here. Drops a render still running.
    ~ProjectBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Double-click-to-open (see FileAssociation.h). Called by Main.cpp with
    // a .loomproj path from the command line. coldStart: this launch's own
    // argument, loaded straight away since the frontend hasn't mounted yet
    // and will fetch the fresh graph itself. Otherwise a second launch was
    // forwarded here (anotherInstanceStarted): a clean project loads at
    // once, a dirty one is parked in pendingShellOpenFile and the frontend
    // asks the user first (project-open-request, answered through
    // resolvePendingProjectOpen). Either way the frontend hears the outcome
    // through project-opened.
    void openProjectFileFromShell (const juce::File& file, bool coldStart);

private:
    // args[0] = { format: "wav"|"flac", bitDepth, sampleRate (0 = device
    // rate), startBeats, endBeats, tailSeconds, normalize, dither }. Opens
    // a save dialog, then renders offline with the device detached.
    // Completes once the file is written, cancelled or failed:
    // { ok, cancelled, error, path, peakDb, seconds }. Progress arrives on
    // the "song-export-progress" push meanwhile.
    void handleExportSong (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    juce::var handleCancelSongExport();
    void beginSongExport (const SongExportSettings& settings, std::function<void (juce::var)> complete);
    void finishSongExport (const SongExportResult& result, std::function<void (juce::var)> complete);

    // 30Hz tick, while an export runs: { active, progress, phase }.
    void pushSongExportProgressEvent();

    // Subgraph freeze. args = (nodeId, startBar from 1, bars). Plans the
    // freeze (ProjectController::planFreeze), detaches the device and
    // renders. Completes { ok, cancelled, error } once the render is applied
    // (commitFreeze), cancelled or failed; the frontend then resyncs.
    // Progress arrives on "freeze-progress" { active, nodeId, progress }.
    void handleFreezeNode (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void finishFreeze (const FreezeRenderResult& result, std::function<void (juce::var)> complete);
    juce::var handleCancelFreeze();
    // args = (nodeId). One undo step. Returns bool.
    juce::var handleUnfreezeNode (const juce::Array<juce::var>& args);
    void pushFreezeProgressEvent();

    // Shared by openProjectFileFromShell and handleResolvePendingProjectOpen:
    // load, resync MIDI mappings, push project-opened {ok, fileName}.
    bool loadProjectFromShellFile (const juce::File& file);
    bool loadBehindSplash (const juce::String& name, const std::function<bool()>& load);

    // Frontend's answer to project-open-request. args[0]: accepted. Loads
    // pendingShellOpenFile on true, drops it either way. The path itself
    // never crosses the bridge, same rule as handleLoadProject.
    juce::var handleResolvePendingProjectOpen (const juce::Array<juce::var>& args);

    // Both browse via a native file chooser, same rationale as
    // handleLoadPlugin (no filesystem path ever crosses the bridge).
    // Completes asynchronously. Save (args[0] false or absent) writes
    // straight to the current project file when there is one, and only
    // browses for an unsaved project. Save As (args[0] true) always browses.
    void handleSaveProject (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleLoadProject (std::function<void (juce::var)> complete);

    // File > New Project: synchronous, unlike Save/Load above — there's no
    // file chooser involved, just an in-memory reset (see
    // ProjectController::newProject's own doc comment). Always succeeds, but
    // still returns a bool (always true) rather than void so store.ts's
    // action can follow the exact same "await bridge call, then refresh()"
    // shape saveProject/loadProject already use.
    juce::var handleNewProject();

    // File > Examples. The example projects are compiled into Loom.exe
    // (LoomExamples, examples/ in the source tree), so the portable exe has
    // them too. listExamples returns their names, sorted, without the
    // .loomproj extension. openExample(args[0] = name) loads one as an
    // untitled project (ProjectController::loadUntitledProjectFromXml) and
    // returns a bool. The frontend asks about unsaved changes first.
    juce::var handleListExamples();
    juce::var handleOpenExample (const juce::Array<juce::var>& args);

    // Settings panel, General tab: fires from the same 30Hz timerCallback as
    // every other poll in this class, but only actually does anything once
    // every appSettings.getAutosaveIntervalMinutes() (autosaveTicksElapsed
    // counts 30Hz ticks rather than this needing its own juce::Timer — one
    // fewer timer to reason about lifetime for). No-ops unless autosave is
    // enabled, a project has already been saved/opened this session
    // (ProjectController::getCurrentProjectFile() is valid — see its own
    // comment: there is nothing to silently overwrite before that), and
    // ProjectController::isDirty() says something has actually changed
    // since the last save/load — an unchanged project is never rewritten
    // just because the interval elapsed.
    void maybeAutosave();
    int autosaveTicksElapsed = 0;

    std::unique_ptr<juce::FileChooser> projectFileChooser;

    // A double-clicked project waiting on the user's "discard unsaved
    // changes?" answer. See openProjectFileFromShell.
    juce::File pendingShellOpenFile;

    // Song export (handleExportSong) — same lifetime rationale again.
    std::unique_ptr<juce::FileChooser> songExportChooser;

    // Song export: declared after controller, whose graph/transport/router
    // it binds, so it is destroyed (stopping its worker) before them.
    // ctx.offlineRenderActive spans the whole run, device detach to reattach;
    // transport bridge calls are refused while it is set.
    SongExporter songExporter { controller.getAudioProcessorGraph(), controller.getTransportState(),
                                controller.getModulationRouter() };
    int lastSongExportProgressPermille = -1;
    bool songExportRunning = false;

    // Freeze render state. freezeTarget is set for the whole run, device
    // detach to reattach. The renderer itself is the controller's.
    FreezeRenderer& freezeRenderer { controller.getFreezeRenderer() };
    std::optional<ProjectController::FreezePlan> pendingFreezePlan;
    NodeId freezeTarget = invalidNodeId;
    int lastFreezeProgressPermille = -1;

    JUCE_DECLARE_NON_COPYABLE (ProjectBridge)
};

} // namespace loom
