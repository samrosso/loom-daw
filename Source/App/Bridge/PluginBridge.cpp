#include "PluginBridge.h"
#include "BridgeArgs.h"
#include "../../PluginHosting/PluginHost.h"
#include "../../PluginHosting/PluginIdentifier.h"

namespace loom
{

using namespace bridge;

namespace
{
    // Upsert by identifier, never replace.
    // Known plugins must not vanish mid-scan.
    void mergePluginInfo (std::vector<AvailablePluginInfo>& target, const std::vector<AvailablePluginInfo>& freshlyFound)
    {
        for (const auto& found : freshlyFound)
        {
            auto existing = std::find_if (target.begin(), target.end(), [&] (const AvailablePluginInfo& p)
            {
                // Path case or separators must not duplicate rows.
                return PluginIdentifier::same (p.identifier, found.identifier);
            });

            if (existing != target.end())
                *existing = found;
            else
                target.push_back (found);
        }
    }

    bool containsFolder (const juce::StringArray& folders, const juce::String& folder)
    {
        return std::any_of (folders.begin(), folders.end(), [&] (const juce::String& f)
                            { return juce::File (f) == juce::File (folder); });
    }
}

namespace
{
    // `patch` lets the frontend skip a full refetch.
    juce::var pluginLoadResultToVar (const ProjectController::PluginLoadResult& result,
                                     const juce::var& patch = juce::var())
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("id", static_cast<int64_t> (result.id));
        obj->setProperty ("error", result.error);
        if (! patch.isVoid())
            obj->setProperty ("patch", patch);
        return juce::var (obj);
    }
}

PluginBridge::PluginBridge (BridgeContext& context)
    : BridgeModule (context)
{
    // Editor opened or closed outside a bridge call.
    controller.setPluginGuiStateCallback ([this] (NodeId id, bool visible) { pushPluginGuiStateEvent (id, visible); });
}

void PluginBridge::start()
{
    // Seed from cache, so the picker isn't empty at launch.
    availablePlugins = pluginCache.load();
    failedPlugins = pluginCache.loadFailed();

    if (! appSettings.arePluginFoldersSeeded())
    {
        auto folders = appSettings.getPluginFolders();
        for (const auto& folder : PluginHost::standardPluginFolders())
            if (! containsFolder (folders, folder))
                folders.add (folder);
        appSettings.setPluginFolders (folders);
        appSettings.markPluginFoldersSeeded();
    }

    // Before any project load, or every plugin is re-vetted.
    pluginVettingCache = std::make_shared<PluginVettingCache>();
    controller.setPluginVettingCache (pluginVettingCache);
    pluginInstantiationWorker.setPersistentVetting (pluginVettingCache);

    // Background sweep of last session's folders.
    // Merge while scanning: results are partial.
    // On completion, resync fully and persist the cache.
    pluginDirectoryScanner.setProgressCallback ([this] (bool scanning, const std::vector<AvailablePluginInfo>& foundSoFar,
                                                        const std::vector<FailedPluginInfo>& failedSoFar)
    {
        if (scanning)
        {
            mergePluginInfo (availablePlugins, foundSoFar);
        }
        else
        {
            availablePlugins.assign (foundSoFar.begin(), foundSoFar.end());
            failedPlugins.assign (failedSoFar.begin(), failedSoFar.end());
            pluginCache.save (availablePlugins, failedPlugins);
        }
        pushPluginScanProgressEvent (scanning, availablePlugins.size());
    });
    startPluginScan();
}

void PluginBridge::tick (BridgeTick& tick)
{
    // The only route for plugin-side param changes to the UI.
    for (const auto& change : tick.nodeState.pluginParamChanges)
        ctx.pushParamChanged (change.nodeId, change.paramId, change.value);
    tick.mark ("pluginParams");

    // Same polling cadence as params.
    for (const auto& change : controller.syncPluginCrashState())
        pushPluginCrashedEvent (change.nodeId, change.crashed);
    tick.mark ("pluginCrash");
}

void PluginBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("showPluginGui", this, &PluginBridge::handleShowPluginGui);
    r.add ("hidePluginGui", this, &PluginBridge::handleHidePluginGui);
    r.add ("mapParameter", this, &PluginBridge::handleMapParameter);
    r.add ("getPluginParamList", this, &PluginBridge::handleGetPluginParamList);
    r.add ("setPluginBusEnabled", this, &PluginBridge::handleSetPluginBusEnabled);
    r.add ("getPluginFolders", this, &PluginBridge::handleGetPluginFolders);
    r.add ("setPluginFolders", this, &PluginBridge::handleSetPluginFolders);
    r.add ("getSuggestedPluginFolders", this, &PluginBridge::handleGetSuggestedPluginFolders);
    r.add ("getFailedPlugins", this, &PluginBridge::handleGetFailedPlugins);
    r.add ("retryFailedPluginScans", this, &PluginBridge::handleRetryFailedPluginScans);
    r.add ("browsePluginFolder", this, &PluginBridge::handleBrowsePluginFolder);
    r.add ("getAvailablePlugins", this, &PluginBridge::handleGetAvailablePlugins);
    r.add ("instantiatePlugin", this, &PluginBridge::handleInstantiatePlugin);
    r.add ("setPluginFavorite", this, &PluginBridge::handleSetPluginFavorite);
    r.add ("simulatePluginCrash", this, &PluginBridge::handleSimulatePluginCrash);
    r.add ("restartPlugin", this, &PluginBridge::handleRestartPlugin);
}

juce::var PluginBridge::handleShowPluginGui (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    controller.reloadMetadataOnlyPlugin (nodeId, sampleRate, blockSize);
    return juce::var (controller.showPluginGui (nodeId));
}

juce::var PluginBridge::handleHidePluginGui (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    controller.hidePluginGui (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return juce::var (true);
}

juce::var PluginBridge::handleMapParameter (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const bool exposed = static_cast<bool> (args[2]);

    // Only the `exposed` flag changes. False for unknown node.
    const auto before = snapshotGraphTopology();
    controller.mapParameter (nodeId, paramId, exposed);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var PluginBridge::handleGetPluginParamList (const juce::Array<juce::var>& args)
{
    juce::Array<juce::var> rows;
    if (! hasArgs (args, 1))
        return juce::var (rows);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto& nodes = controller.getGraphModel().getAllNodes();
    const auto it = nodes.find (nodeId);
    if (it == nodes.end() || it->second.kind != NodeKind::PluginInstance)
        return juce::var (rows);

    for (const auto& p : it->second.params)
    {
        juce::Array<juce::var> row;
        row.add (static_cast<int> (p.id));
        row.add (p.name);
        rows.add (juce::var (row));
    }
    return juce::var (rows);
}

// M11
juce::var PluginBridge::handleSetPluginBusEnabled (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto busIndex = static_cast<int> (args[1]);
    const bool enabled = static_cast<bool> (args[2]);

    // Rebuilt ports plus orphaned wires.
    const auto before = snapshotGraphTopology();
    if (! controller.setPluginBusEnabled (nodeId, busIndex, enabled))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var PluginBridge::handleGetPluginFolders() const
{
    juce::Array<juce::var> folders;
    for (const auto& folder : appSettings.getPluginFolders())
        folders.add (folder);
    return juce::var (folders);
}

juce::var PluginBridge::handleSetPluginFolders (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    juce::StringArray folders;
    if (const auto* foldersArray = args[0].getArray())
        for (const auto& f : *foldersArray)
            folders.add (f.toString());

    appSettings.setPluginFolders (folders);
    startPluginScan();
    return juce::var (true);
}

void PluginBridge::handleBrowsePluginFolder (std::function<void (juce::var)> complete)
{
    pluginFolderChooser = std::make_unique<juce::FileChooser> ("Choose a folder to scan for plugins...");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;

    pluginFolderChooser->launchAsync (chooserFlags, [complete] (const juce::FileChooser& fc)
    {
        const auto folder = fc.getResult();
        complete (folder.isDirectory() ? juce::var (folder.getFullPathName()) : juce::var());
    });
}

juce::var PluginBridge::handleGetAvailablePlugins() const
{
    // Favorites first. Stable partition keeps the rest ordered.
    auto ordered = availablePlugins;
    std::stable_partition (ordered.begin(), ordered.end(), [this] (const AvailablePluginInfo& p)
    {
        return appSettings.isPluginFavorite (p.identifier);
    });

    juce::Array<juce::var> plugins;
    for (const auto& p : ordered)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("id", p.identifier);
        obj->setProperty ("name", p.name);
        obj->setProperty ("vendor", p.vendor);
        obj->setProperty ("format", p.format);
        obj->setProperty ("favorite", appSettings.isPluginFavorite (p.identifier));
        plugins.add (juce::var (obj));
    }
    return juce::var (plugins);
}

void PluginBridge::handleInstantiatePlugin (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 3))
    {
        complete (pluginLoadResultToVar ({ invalidNodeId, {}, "expected [nodeId, pluginId, sandboxed]" }));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto pluginId = args[1].toString();
    const bool sandboxed = static_cast<bool> (args[2]);
    const bool joinNodeAdd = args.size() > 3 && static_cast<bool> (args[3]);

    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);

    // The slow load runs on a background thread.
    // Completion fires on the message thread.
    pluginInstantiationWorker.beginLoad (pluginId, sandboxed, sampleRate, blockSize,
        [this, nodeId, pluginId, sandboxed, joinNodeAdd, sampleRate, blockSize, complete] (PreparedPluginLoad prepared)
    {
        const auto before = snapshotGraphTopology();
        const auto result = controller.finishInstantiatePlugin (nodeId, pluginId, sandboxed, sampleRate, blockSize,
                                                                 std::move (prepared), joinNodeAdd);
        complete (pluginLoadResultToVar (result, result.id != invalidNodeId
                                                     ? graphwire::nodePatchToVar (controller, nodeId, before)
                                                     : juce::var()));
    });
}

juce::var PluginBridge::handleSetPluginFavorite (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    appSettings.setPluginFavorite (args[0].toString(), static_cast<bool> (args[1]));
    return juce::var (true);
}

void PluginBridge::pushPluginScanProgressEvent (bool scanning, size_t foundCount)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("scanning", scanning);
    obj->setProperty ("found", static_cast<int> (foundCount));
    obj->setProperty ("failed", static_cast<int> (failedPlugins.size()));
    pushEvent ("plugin-scan-progress", juce::var (obj));
}

void PluginBridge::startPluginScan (bool retryFailed)
{
    // availablePlugins is the skip-cache basis for the scan.
    pluginDirectoryScanner.startScan (appSettings.getPluginFolders(), availablePlugins, failedPlugins, retryFailed);
}

juce::var PluginBridge::handleGetSuggestedPluginFolders() const
{
    const auto current = appSettings.getPluginFolders();
    juce::Array<juce::var> folders;
    for (const auto& folder : PluginHost::standardPluginFolders())
        if (! containsFolder (current, folder))
            folders.add (folder);
    return juce::var (folders);
}

juce::var PluginBridge::handleGetFailedPlugins() const
{
    juce::Array<juce::var> list;
    for (const auto& f : failedPlugins)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("path", f.path);
        obj->setProperty ("format", f.format);
        obj->setProperty ("reason", f.reason);
        obj->setProperty ("willRetry", ! f.isSticky());
        list.add (juce::var (obj));
    }
    return juce::var (list);
}

juce::var PluginBridge::handleRetryFailedPluginScans()
{
    startPluginScan (true);
    return juce::var (true);
}

juce::var PluginBridge::handleSimulatePluginCrash (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    controller.simulatePluginCrash (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return juce::var (true);
}

juce::var PluginBridge::handleRestartPlugin (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    // The `crashed` flag flips back.
    const auto before = snapshotGraphTopology();
    if (! controller.restartPlugin (nodeId, sampleRate, blockSize))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

void PluginBridge::pushPluginGuiStateEvent (NodeId id, bool visible)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("nodeId", static_cast<int64_t> (id));
    obj->setProperty ("visible", visible);
    pushEvent ("plugin-gui-state", juce::var (obj));
}

void PluginBridge::pushPluginCrashedEvent (NodeId id, bool crashed)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("nodeId", static_cast<int64_t> (id));
    obj->setProperty ("crashed", crashed);
    pushDiscreteEvent ("plugin-crashed", juce::var (obj));   // syncPluginCrashState reports changes only
}

} // namespace loom
