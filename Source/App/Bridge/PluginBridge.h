#pragma once

#include "BridgeModule.h"
#include "../../PluginHosting/PluginCache.h"
#include "../../PluginHosting/PluginDirectoryScanner.h"
#include "../../PluginHosting/PluginInstantiationWorker.h"

namespace loom
{

/*  Plugin hosting: folder settings, the background scan and its cache, the
    picker catalogue, instantiation off the message thread, editor windows,
    bus toggles, parameter mapping, crash simulation and restart. Its tick
    forwards plugin-side param changes and crash state to the frontend. */
class PluginBridge final : public BridgeModule
{
public:
    explicit PluginBridge (BridgeContext& context);

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Seeds the picker from the cache and starts the first folder sweep.
    void start();

private:
    juce::var handleShowPluginGui (const juce::Array<juce::var>& args);
    juce::var handleHidePluginGui (const juce::Array<juce::var>& args);
    juce::var handleMapParameter (const juce::Array<juce::var>& args);
    juce::var handleSetPluginBusEnabled (const juce::Array<juce::var>& args);   // M11

    juce::var handleGetPluginFolders() const;
    juce::var handleSetPluginFolders (const juce::Array<juce::var>& args);

    // Browses for a folder via a native chooser (same "no filesystem path
    // crosses the bridge except as a result" precedent as handleLoadPlugin
    // used to) — completes asynchronously.
    void handleBrowsePluginFolder (std::function<void (juce::var)> complete);
    juce::var handleGetAvailablePlugins() const;

    // Fills in a node the palette's "Plugin" entry already added empty —
    // see ProjectController::instantiatePlugin. Unlike handleRestartPlugin,
    // completes asynchronously (same shape as handleBrowsePluginFolder):
    // the slow, blocking part (an isolated child-process scan, or a
    // sandboxed worker-process launch+handshake) runs on
    // pluginInstantiationWorker's own background thread rather than the
    // message thread, so it no longer freezes the WebView while a plugin
    // loads — see ProjectController::finishInstantiatePlugin.
    void handleInstantiatePlugin (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Favorites: stars/unstars a plugin (by its catalogue id) for the
    // picker's favorites-first ordering — see AppSettings::setPluginFavorite
    // and handleGetAvailablePlugins' own sort.
    juce::var handleSetPluginFavorite (const juce::Array<juce::var>& args);
    void pushPluginScanProgressEvent (bool scanning, size_t foundCount);
    void startPluginScan();

    juce::var handleSimulatePluginCrash (const juce::Array<juce::var>& args);
    juce::var handleRestartPlugin (const juce::Array<juce::var>& args);

    void pushPluginGuiStateEvent (NodeId id, bool visible);

    // M9, §5.3/§8/§6.1: pushes the "plugin-crashed" event the guide's own
    // §6.1 event list already names — see ProjectController::
    // syncPluginCrashState's doc comment for why this needs the same push
    // mechanism as pushPluginGuiStateEvent rather than pull-after-mutate.
    void pushPluginCrashedEvent (NodeId id, bool crashed);

    // Same lifetime rationale project/plugin-folder browses have always
    // used here — kept alive between launchAsync() and its completion
    // callback, separate from projectFileChooser so the two browses can't
    // clobber each other if somehow both were in flight at once.
    std::unique_ptr<juce::FileChooser> pluginFolderChooser;
    PluginCache pluginCache;
    PluginDirectoryScanner pluginDirectoryScanner;

    // Backs handleInstantiatePlugin's async completion — see its own
    // comment and PluginInstantiationWorker's class comment.
    PluginInstantiationWorker pluginInstantiationWorker;
    std::vector<AvailablePluginInfo> availablePlugins;

    // Shared with ProjectController's scanner and the worker's, so a plugin
    // vetted in an earlier launch loads without another isolated child.
    // Created in start(), never in tests. See PluginVettingCache.
    std::shared_ptr<PluginVettingCache> pluginVettingCache;

    JUCE_DECLARE_NON_COPYABLE (PluginBridge)
};

} // namespace loom
