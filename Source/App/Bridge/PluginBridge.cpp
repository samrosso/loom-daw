#include "PluginBridge.h"
#include "BridgeArgs.h"
#include "../../PluginHosting/PluginIdentifier.h"

namespace loom
{

using namespace bridge;

namespace
{
    // §8, M10 polish: upserts `freshlyFound` into `target` by identifier
    // (file path) rather than replacing it outright — used while a
    // PluginDirectoryScanner sweep is still in progress, so a plugin the
    // cache already knew about doesn't briefly vanish from the picker just
    // because this sweep hasn't reached it yet. See PluginBridge::start
    // for the full-resync-on-completion half of this.
    void mergePluginInfo (std::vector<AvailablePluginInfo>& target, const std::vector<AvailablePluginInfo>& freshlyFound)
    {
        for (const auto& found : freshlyFound)
        {
            auto existing = std::find_if (target.begin(), target.end(), [&] (const AvailablePluginInfo& p)
            {
                // Case or separator differences in a path must not
                // add a second picker row for the same plugin.
                return PluginIdentifier::same (p.identifier, found.identifier);
            });

            if (existing != target.end())
                *existing = found;
            else
                target.push_back (found);
        }
    }
}

namespace
{
    // `patch` (handleInstantiatePlugin only) is the loaded node's
    // graphwire::nodePatchToVar result, so the frontend patches that one node
    // instead of refetching the whole graph.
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
    // §5.2/§6.1: a plugin editor opening or closing outside a bridge call.
    controller.setPluginGuiStateCallback ([this] (NodeId id, bool visible) { pushPluginGuiStateEvent (id, visible); });
}

void PluginBridge::start()
{
    // §8, M10 polish: seed the catalogue from last session's cache before
    // the fresh sweep starts, so the picker has last-known-good results the
    // instant the app opens rather than sitting empty until the sweep
    // re-finds them. See PluginCache's class comment.
    availablePlugins = pluginCache.load();

    // Before any project load can reach a scanner: without this, every
    // launch re-vets every plugin a project uses in its own child process.
    pluginVettingCache = std::make_shared<PluginVettingCache>();
    controller.setPluginVettingCache (pluginVettingCache);
    pluginInstantiationWorker.setPersistentVetting (pluginVettingCache);

    // Sweep whatever folders were configured last session, in the
    // background, before the user asks for the plugin picker. See
    // AppSettings/PluginDirectoryScanner's class comments. While a sweep is
    // running, merge rather than replace: `foundSoFar` only holds what this
    // sweep has reached, and blowing away the cache-seeded list with that
    // partial set would recreate the "picker is empty until the scan
    // catches up" problem the cache exists to avoid. Once a sweep completes,
    // `foundSoFar` is the authoritative set for the configured folders, so
    // that's the point to fully resync (dropping anything no longer found,
    // e.g. an uninstalled plugin) and persist the result for next launch.
    pluginDirectoryScanner.setProgressCallback ([this] (bool scanning, const std::vector<AvailablePluginInfo>& foundSoFar)
    {
        if (scanning)
        {
            mergePluginInfo (availablePlugins, foundSoFar);
        }
        else
        {
            availablePlugins.assign (foundSoFar.begin(), foundSoFar.end());
            pluginCache.save (availablePlugins);
        }
        pushPluginScanProgressEvent (scanning, availablePlugins.size());
    });
    startPluginScan();
}

void PluginBridge::tick (BridgeTick& tick)
{
    // §6.1/§5.2: the only way the frontend learns about a parameter changed
    // from inside a plugin's own GUI (or automation). Bounded by exposed-param
    // count, see ProjectController::pollAllNodeState.
    for (const auto& change : tick.nodeState.pluginParamChanges)
        ctx.pushParamChanged (change.nodeId, change.paramId, change.value);
    tick.mark ("pluginParams");

    // M9, §5.3/§8: same polling cadence as the param poll above. See
    // ProjectController::syncPluginCrashState's doc comment.
    for (const auto& change : controller.syncPluginCrashState())
        pushPluginCrashedEvent (change.nodeId, change.crashed);
    tick.mark ("pluginCrash");
}

void PluginBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("showPluginGui", this, &PluginBridge::handleShowPluginGui);
    r.add ("hidePluginGui", this, &PluginBridge::handleHidePluginGui);
    r.add ("mapParameter", this, &PluginBridge::handleMapParameter);
    r.add ("setPluginBusEnabled", this, &PluginBridge::handleSetPluginBusEnabled);
    r.add ("getPluginFolders", this, &PluginBridge::handleGetPluginFolders);
    r.add ("setPluginFolders", this, &PluginBridge::handleSetPluginFolders);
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

    return juce::var (controller.showPluginGui (static_cast<NodeId> (static_cast<int64_t> (args[0]))));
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

    // Node patch: only this param's `exposed` flag changes. False for an
    // unknown node, where there is nothing to patch.
    const auto before = snapshotGraphTopology();
    controller.mapParameter (nodeId, paramId, exposed);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

// M11
juce::var PluginBridge::handleSetPluginBusEnabled (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto busIndex = static_cast<int> (args[1]);
    const bool enabled = static_cast<bool> (args[2]);

    // Node patch: the rebuilt port list plus any wire the toggle orphaned.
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
    // Favorites sort first wherever this catalogue is listed. A stable
    // partition, so everything else keeps its existing order (scan/cache
    // order, not alphabetical) rather than being re-sorted wholesale just
    // because favorites moved to the front.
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

    // The blocking part (isolated child-process scan, or sandboxed
    // worker-process launch+handshake) runs on pluginInstantiationWorker's
    // background thread (see its class comment). Its completion always fires
    // back on the message thread, so finishInstantiatePlugin() (which
    // touches graphModel/projectState) is safe to call directly from here.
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
    pushEvent ("plugin-scan-progress", juce::var (obj));
}

void PluginBridge::startPluginScan()
{
    // availablePlugins is seeded from pluginCache at construction and kept
    // in sync with every completed sweep since, so it's the best
    // "last known good" catalogue to hand in as the skip-cache basis. See
    // PluginDirectoryScanner::startScan's comment.
    pluginDirectoryScanner.startScan (appSettings.getPluginFolders(), availablePlugins);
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
    // Node patch: same descriptor, but its `crashed` flag flips back.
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
