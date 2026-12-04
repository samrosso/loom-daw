#include "ProjectBridge.h"
#include "BridgeArgs.h"
#include "../LoomAudioEngine.h"
#include <LoomExamples.h>

namespace loom
{

using namespace bridge;

namespace
{
    // Index of the embedded example whose file name, minus .loomproj, is
    // `name`; -1 when there is none.
    int findExample (const juce::String& name)
    {
        for (int i = 0; i < LoomExamples::namedResourceListSize; ++i)
            if (juce::File::createFileWithoutCheckingPath (LoomExamples::originalFilenames[i])
                    .getFileNameWithoutExtension() == name)
                return i;
        return -1;
    }

    juce::var songExportResultToVar (const SongExportResult& result)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("ok", result.ok);
        obj->setProperty ("cancelled", result.cancelled);
        obj->setProperty ("error", result.error);
        obj->setProperty ("path", result.ok ? result.file.getFullPathName() : juce::String());
        obj->setProperty ("peakDb", result.peakDb);
        obj->setProperty ("seconds", result.seconds);
        return juce::var (obj);
    }

    juce::var songExportFailure (const juce::String& error, bool cancelled = false)
    {
        SongExportResult result;
        result.error = error;
        result.cancelled = cancelled;
        return songExportResultToVar (result);
    }

    juce::var freezeResultToVar (bool ok, bool cancelled, const juce::String& error)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("ok", ok);
        obj->setProperty ("cancelled", cancelled);
        obj->setProperty ("error", error);
        return juce::var (obj);
    }
}

ProjectBridge::~ProjectBridge()
{
    if (freezeTarget != invalidNodeId)
        freezeRenderer.abandon();
}

void ProjectBridge::tick (BridgeTick& tick)
{
    if (songExportRunning)
        pushSongExportProgressEvent();
    if (freezeTarget != invalidNodeId)
        pushFreezeProgressEvent();
    tick.mark ("songExport");

    maybeAutosave();
    tick.mark ("autosave");
}

void ProjectBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("exportSong", this, &ProjectBridge::handleExportSong);
    r.add ("cancelSongExport", this, &ProjectBridge::handleCancelSongExport);
    r.add ("freezeNode", this, &ProjectBridge::handleFreezeNode);
    r.add ("cancelFreeze", this, &ProjectBridge::handleCancelFreeze);
    r.add ("unfreezeNode", this, &ProjectBridge::handleUnfreezeNode);
    r.add ("saveProject", this, &ProjectBridge::handleSaveProject);
    r.add ("loadProject", this, &ProjectBridge::handleLoadProject);
    r.add ("newProject", this, &ProjectBridge::handleNewProject);
    r.add ("resolvePendingProjectOpen", this, &ProjectBridge::handleResolvePendingProjectOpen);
    r.add ("listExamples", this, &ProjectBridge::handleListExamples);
    r.add ("openExample", this, &ProjectBridge::handleOpenExample);
}

juce::var ProjectBridge::handleListExamples()
{
    juce::StringArray names;
    for (int i = 0; i < LoomExamples::namedResourceListSize; ++i)
    {
        const auto file = juce::File::createFileWithoutCheckingPath (LoomExamples::originalFilenames[i]);
        if (file.hasFileExtension ("loomproj"))
            names.add (file.getFileNameWithoutExtension());
    }
    names.sortNatural();

    juce::Array<juce::var> result;
    for (const auto& name : names)
        result.add (name);
    return juce::var (result);
}

juce::var ProjectBridge::handleOpenExample (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1) || ctx.offlineRenderActive)
        return juce::var (false);

    const auto index = findExample (args[0].toString());
    if (index < 0)
        return juce::var (false);

    int size = 0;
    const auto* data = LoomExamples::getNamedResource (LoomExamples::namedResourceList[index], size);
    if (data == nullptr || size <= 0)
        return juce::var (false);

    const auto xml = juce::String::fromUTF8 (data, size);
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const bool ok = loadBehindSplash (args[0].toString(),
                                      [&] { return controller.loadUntitledProjectFromXml (xml, sampleRate, blockSize); });
    juce::Logger::writeToLog ("Example " + args[0].toString() + (ok ? " loaded" : " failed to load"));

    if (ok)
        ctx.projectChanged (ProjectChange::replaced);
    return juce::var (ok);
}

void ProjectBridge::handleSaveProject (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    const bool saveAs = hasArgs (args, 1) && static_cast<bool> (args[0]);
    const auto current = controller.getCurrentProjectFile();

    // Ctrl+S on a project that already has a file: no dialog, same as
    // every other desktop app. The autosave writes to this same file.
    if (! saveAs && current != juce::File{} && current.getParentDirectory().isDirectory())
    {
        complete (juce::var (controller.saveProjectToFile (current)));
        return;
    }

    projectFileChooser = std::make_unique<juce::FileChooser> ("Save Loom project...", current, "*.loomproj");

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    projectFileChooser->launchAsync (chooserFlags, [this, complete] (const juce::FileChooser& fc)
    {
        auto file = fc.getResult();

        if (file == juce::File{})
        {
            complete (juce::var (false));
            return;
        }

        if (! file.hasFileExtension ("loomproj"))
            file = file.withFileExtension ("loomproj");

        complete (juce::var (controller.saveProjectToFile (file)));
    });
}

void ProjectBridge::handleLoadProject (std::function<void (juce::var)> complete)
{
    projectFileChooser = std::make_unique<juce::FileChooser> ("Open Loom project...", juce::File{}, "*.loomproj");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;

    projectFileChooser->launchAsync (chooserFlags, [this, complete] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();

        // A load replaces the graph an export or freeze render is playing.
        if (! file.existsAsFile() || ctx.offlineRenderActive)
        {
            complete (juce::var (false));
            return;
        }

        const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
        const bool ok = loadBehindSplash (file.getFileNameWithoutExtension(),
                                          [&] { return controller.loadProjectFromFile (file, sampleRate, blockSize); });
        if (ok)
        {
            // New ids: back to sending everything until the canvas reports.
            ctx.projectChanged (ProjectChange::replaced);
        }
        complete (juce::var (ok));
    });
}

bool ProjectBridge::loadBehindSplash (const juce::String& name, const std::function<bool()>& load)
{
    if (ctx.projectLoadStarting)
        ctx.projectLoadStarting (name);

    const bool ok = load();

    if (ctx.projectLoadEnded)
        ctx.projectLoadEnded (ok);

    return ok;
}

juce::var ProjectBridge::handleNewProject()
{
    if (ctx.offlineRenderActive)
        return juce::var (false);

    controller.newProject (appSettings.getDefaultTempo());
    ctx.projectChanged (ProjectChange::replaced);
    return juce::var (true);
}

juce::var ProjectBridge::handleResolvePendingProjectOpen (const juce::Array<juce::var>& args)
{
    const auto file = std::exchange (pendingShellOpenFile, juce::File{});
    const bool accepted = hasArgs (args, 1) && static_cast<bool> (args[0]);

    if (! accepted || file == juce::File{})
        return juce::var (false);

    return juce::var (loadProjectFromShellFile (file));
}

bool ProjectBridge::loadProjectFromShellFile (const juce::File& file)
{
    if (ctx.offlineRenderActive)
        return false;

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    const bool ok = loadBehindSplash (file.getFileNameWithoutExtension(),
                                      [&] { return controller.loadProjectFromFile (file, sampleRate, blockSize); });
    juce::Logger::writeToLog ("Shell open: " + file.getFullPathName() + (ok ? " loaded" : " failed to load"));

    if (ok)
    {
        ctx.projectChanged (ProjectChange::replaced);
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", ok);
    obj->setProperty ("fileName", file.getFileName());
    pushEvent ("project-opened", juce::var (obj));
    return ok;
}

void ProjectBridge::openProjectFileFromShell (const juce::File& file, bool coldStart)
{
    if (! file.existsAsFile())
        return;

    if (coldStart)
    {
        // The page is still loading, so project-opened goes nowhere. Its
        // initial fetch picks up the loaded graph. A failure needs its own
        // channel since no frontend is listening yet.
        if (! loadProjectFromShellFile (file))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Loom",
                                                    "Could not open " + file.getFileName()
                                                        + ". It is missing or not a valid Loom project.");
        return;
    }

    if (! controller.isDirty())
    {
        loadProjectFromShellFile (file);
        return;
    }

    pendingShellOpenFile = file;
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("fileName", file.getFileName());
    pushEvent ("project-open-request", juce::var (obj));
}

void ProjectBridge::handleExportSong (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (ctx.offlineRenderActive)
    {
        complete (songExportFailure ("An export is already running"));
        return;
    }

    if (! hasArgs (args, 1) || ! args[0].isObject())
    {
        complete (songExportFailure ("Missing export options"));
        return;
    }

    const auto& opts = args[0];
    SongExportSettings settings;
    settings.format = opts.getProperty ("format", "wav").toString() == "flac" ? SongExportSettings::Format::flac
                                                                               : SongExportSettings::Format::wav;
    settings.bitDepth = static_cast<int> (opts.getProperty ("bitDepth", 24));
    settings.sampleRate = static_cast<double> (opts.getProperty ("sampleRate", 0.0));
    settings.startBeats = static_cast<double> (opts.getProperty ("startBeats", 0.0));
    settings.endBeats = static_cast<double> (opts.getProperty ("endBeats", 0.0));
    settings.tailSeconds = static_cast<double> (opts.getProperty ("tailSeconds", 2.0));
    settings.normalize = static_cast<bool> (opts.getProperty ("normalize", false));
    settings.dither = static_cast<bool> (opts.getProperty ("dither", true));

    // 0 = follow the device, which is also what the user has been hearing.
    if (settings.sampleRate <= 0.0)
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        settings.sampleRate = device != nullptr ? device->getCurrentSampleRate() : 48000.0;
    }

    const auto extension = settings.format == SongExportSettings::Format::flac ? juce::String ("flac") : juce::String ("wav");
    const auto projectFile = controller.getCurrentProjectFile();
    const auto folder = projectFile != juce::File{} ? projectFile.getParentDirectory()
                                                    : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
    const auto baseName = projectFile != juce::File{} ? projectFile.getFileNameWithoutExtension() : juce::String ("Song");
    settings.file = folder.getChildFile (baseName + "." + extension);

    // Refuse bad options before the dialog, not after the user picked a file.
    if (const auto error = SongExporter::validate (settings); error.isNotEmpty())
    {
        complete (songExportFailure (error));
        return;
    }

    songExportChooser = std::make_unique<juce::FileChooser> ("Export song...", settings.file, "*." + extension);

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    songExportChooser->launchAsync (chooserFlags, [this, settings, extension, complete] (const juce::FileChooser& fc) mutable
    {
        auto file = fc.getResult();
        if (file == juce::File{})
        {
            complete (songExportFailure ({}, true));
            return;
        }

        if (! file.hasFileExtension (extension))
            file = file.withFileExtension (extension);

        settings.file = file;
        beginSongExport (settings, std::move (complete));
    });
}

juce::var ProjectBridge::handleCancelSongExport()
{
    songExporter.cancel();
    return juce::var (true);
}

void ProjectBridge::beginSongExport (const SongExportSettings& settings, std::function<void (juce::var)> complete)
{
    if (ctx.offlineRenderActive)
    {
        complete (songExportFailure ("An export is already running"));
        return;
    }

    // A full Stop first: finalizes takes and reattaches every arrangement
    // lane, so the export plays the arrangement, not a manual pick.
    controller.stop();
    ctx.samplePreviewPlayer.stop();
    // Export renders the arrangement even with Live on; published before the
    // device detaches, so its tempo map is adopted. finishSongExport hands
    // Live back through restoreTransportSongRegion().
    controller.beginSongExportArrangement();
    ctx.pushTransportState();

    // Read before detaching: the graph keeps the device's channel count, so
    // its Output node connections stay valid through the offline run.
    const int numOutputs = controller.getAudioProcessorGraph().getTotalNumOutputChannels();

    deviceManager.removeAudioCallback (&ctx.audioEngine);
    ctx.offlineRenderActive = true;
    songExportRunning = true;
    lastSongExportProgressPermille = -1;

    juce::String error;
    const bool started = songExporter.start (settings, ctx.audioEngine.getModulationBlockSize(), numOutputs,
        [this, complete] (const SongExportResult& result) { finishSongExport (result, complete); }, error);

    if (! started)
    {
        SongExportResult failed;
        failed.error = error;
        finishSongExport (failed, std::move (complete));
        return;
    }

    juce::Logger::writeToLog ("Song export: started -> " + settings.file.getFullPathName()
                              + juce::String::formatted (" (%.0f Hz, %d-bit, beats %.3f..%.3f, tail %.1fs)",
                                                          settings.sampleRate, settings.bitDepth,
                                                          settings.startBeats, settings.endBeats, settings.tailSeconds));
}

void ProjectBridge::finishSongExport (const SongExportResult& result, std::function<void (juce::var)> complete)
{
    controller.restoreTransportSongRegion();
    // Reattaching runs audioDeviceAboutToStart, which re-prepares the graph
    // at the device's own rate.
    deviceManager.addAudioCallback (&ctx.audioEngine);
    ctx.offlineRenderActive = false;
    songExportRunning = false;

    ctx.pushTransportState();
    pushSongExportProgressEvent();

    juce::Logger::writeToLog ("Song export: " + juce::String (result.ok ? "done" : result.cancelled ? "cancelled" : "failed")
                              + (result.error.isNotEmpty() ? " - " + result.error : juce::String()));

    if (complete)
        complete (songExportResultToVar (result));
}

void ProjectBridge::pushSongExportProgressEvent()
{
    const bool active = songExportRunning;
    const int permille = active ? juce::roundToInt (songExporter.getProgress() * 1000.0f) : -1;
    const bool encoding = active && songExporter.isEncoding();

    // Encode flips the phase at a fixed fraction, so the permille alone
    // already changes whenever the payload would.
    if (permille == lastSongExportProgressPermille)
        return;
    lastSongExportProgressPermille = permille;

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("active", active);
    obj->setProperty ("progress", active ? permille / 1000.0 : 0.0);
    obj->setProperty ("phase", encoding ? "encode" : "render");
    pushEvent ("song-export-progress", juce::var (obj));
}

void ProjectBridge::handleFreezeNode (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (ctx.offlineRenderActive)
    {
        complete (freezeResultToVar (false, false, "Another render is running"));
        return;
    }

    if (! hasArgs (args, 3))
    {
        complete (freezeResultToVar (false, false, "Missing freeze options"));
        return;
    }

    const auto target = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const int startBar = static_cast<int> (args[1]) - 1;   // the UI counts bars from 1
    const int bars = static_cast<int> (args[2]);

    juce::String error;
    auto plan = controller.planFreeze (target, startBar, bars, error);
    if (! plan.has_value())
    {
        complete (freezeResultToVar (false, false, error));
        return;
    }

    // Same preparation as an export: a full Stop so arrangement lanes play
    // the arrangement, and the device's channel count read before detaching.
    controller.stop();
    ctx.samplePreviewPlayer.stop();
    ctx.pushTransportState();

    const int numOutputs = controller.getAudioProcessorGraph().getTotalNumOutputChannels();

    // The device rate: the player then copies samples unchanged.
    FreezeRenderSettings settings;
    settings.target = target;
    settings.file = plan->file;
    settings.startBeats = plan->startBeats;
    settings.lengthBeats = plan->lengthBeats;
    auto* device = deviceManager.getCurrentAudioDevice();
    settings.sampleRate = device != nullptr ? device->getCurrentSampleRate() : 48000.0;

    deviceManager.removeAudioCallback (&ctx.audioEngine);
    ctx.offlineRenderActive = true;
    freezeTarget = target;
    pendingFreezePlan = std::move (plan);
    lastFreezeProgressPermille = -1;

    const bool started = freezeRenderer.start (settings, ctx.audioEngine.getModulationBlockSize(), numOutputs,
        [this, complete] (const FreezeRenderResult& result) { finishFreeze (result, complete); }, error);

    if (! started)
    {
        FreezeRenderResult failed;
        failed.error = error;
        finishFreeze (failed, std::move (complete));
        return;
    }

    juce::Logger::writeToLog ("Freeze: rendering node " + juce::String ((int64_t) target)
                              + juce::String::formatted (" (bars %d..%d, %.0f Hz) -> ", startBar + 1, startBar + bars,
                                                          settings.sampleRate)
                              + settings.file.getFullPathName());
}

void ProjectBridge::finishFreeze (const FreezeRenderResult& result, std::function<void (juce::var)> complete)
{
    controller.restoreTransportSongRegion();
    deviceManager.addAudioCallback (&ctx.audioEngine);   // re-prepares the graph at the device rate
    ctx.offlineRenderActive = false;

    bool ok = false;
    juce::String error = result.error;
    if (result.ok && pendingFreezePlan.has_value())
    {
        ok = controller.commitFreeze (*pendingFreezePlan, error);
        if (! ok)
            result.file.deleteFile();   // nothing will ever point at it
    }

    freezeTarget = invalidNodeId;
    pendingFreezePlan.reset();

    ctx.pushTransportState();
    pushFreezeProgressEvent();

    juce::Logger::writeToLog ("Freeze: " + juce::String (ok ? "done" : result.cancelled ? "cancelled" : "failed")
                              + (error.isNotEmpty() ? " - " + error : juce::String()));

    if (complete)
        complete (freezeResultToVar (ok, result.cancelled, error));
}

juce::var ProjectBridge::handleCancelFreeze()
{
    freezeRenderer.cancel();
    return juce::var (true);
}

juce::var ProjectBridge::handleUnfreezeNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);
    return juce::var (controller.unfreezeNode (static_cast<NodeId> (static_cast<int64_t> (args[0]))));
}

void ProjectBridge::pushFreezeProgressEvent()
{
    const bool active = freezeTarget != invalidNodeId;
    const int permille = active ? juce::roundToInt (freezeRenderer.getProgress() * 1000.0f) : -1;
    if (permille == lastFreezeProgressPermille)
        return;
    lastFreezeProgressPermille = permille;

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("active", active);
    obj->setProperty ("nodeId", static_cast<int64_t> (freezeTarget));
    obj->setProperty ("progress", active ? permille / 1000.0 : 0.0);
    pushEvent ("freeze-progress", juce::var (obj));
}

void ProjectBridge::maybeAutosave()
{
    if (! appSettings.isAutosaveEnabled())
        return;

    // Counts 30Hz ticks rather than owning a second juce::Timer — see this
    // method's own doc comment in ProjectBridge.h.
    if (++autosaveTicksElapsed < appSettings.getAutosaveIntervalMinutes() * 60 * 30)
        return;
    autosaveTicksElapsed = 0;

    const auto file = controller.getCurrentProjectFile();
    if (file == juce::File{} || ! controller.isDirty())
        return;

    // Fire-and-forget: autosaveToFile() captures a consistent snapshot
    // synchronously (cheap) and hands the actual disk write off to a
    // background thread (potentially slow, on a large project or a slow/
    // network drive) - see its own doc comment in ProjectController.h. A
    // failed write logs itself and re-marks the project dirty so the next
    // tick retries; nothing here needs to react to the outcome directly.
    controller.autosaveToFile (file);
}

} // namespace loom
