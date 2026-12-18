#pragma once

#include "BridgeModule.h"
#include "../../PluginHosting/PluginCache.h"
#include "../../PluginHosting/PluginDirectoryScanner.h"
#include "../../PluginHosting/PluginInstantiationWorker.h"

namespace loom
{

/*  Plugin hosting: scan, catalogue, instantiation, editors and crashes. */
class PluginBridge final : public BridgeModule
{
public:
    explicit PluginBridge (BridgeContext& context);

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Seeds the picker from cache. Starts the first folder sweep.
    void start();

private:
    juce::var handleShowPluginGui (const juce::Array<juce::var>& args);
    juce::var handleHidePluginGui (const juce::Array<juce::var>& args);
    juce::var handleMapParameter (const juce::Array<juce::var>& args);

    // Every param as [[id, name]]. Descriptors carry only exposed ones.
    juce::var handleGetPluginParamList (const juce::Array<juce::var>& args);
    juce::var handleSetPluginBusEnabled (const juce::Array<juce::var>& args);   // M11

    juce::var handleGetPluginFolders() const;
    juce::var handleSetPluginFolders (const juce::Array<juce::var>& args);

    // Standard folders that exist and are not listed yet.
    juce::var handleGetSuggestedPluginFolders() const;

    juce::var handleGetFailedPlugins() const;
    juce::var handleRetryFailedPluginScans();

    // Native folder chooser, async.
    void handleBrowsePluginFolder (std::function<void (juce::var)> complete);
    juce::var handleGetAvailablePlugins() const;

    // Fills an empty plugin node. Async.
    // The slow load is off the message thread.
    void handleInstantiatePlugin (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Stars a plugin for favorites-first ordering.
    juce::var handleSetPluginFavorite (const juce::Array<juce::var>& args);
    void pushPluginScanProgressEvent (bool scanning, size_t foundCount);
    void startPluginScan (bool retryFailed = false);

    juce::var handleSimulatePluginCrash (const juce::Array<juce::var>& args);
    juce::var handleRestartPlugin (const juce::Array<juce::var>& args);

    void pushPluginGuiStateEvent (NodeId id, bool visible);

    // Pushes "plugin-crashed".
    void pushPluginCrashedEvent (NodeId id, bool crashed);

    // Separate chooser, so browses can't clobber.
    std::unique_ptr<juce::FileChooser> pluginFolderChooser;
    PluginCache pluginCache;
    PluginDirectoryScanner pluginDirectoryScanner;

    // Backs handleInstantiatePlugin.
    PluginInstantiationWorker pluginInstantiationWorker;
    std::vector<AvailablePluginInfo> availablePlugins;
    std::vector<FailedPluginInfo> failedPlugins;

    // Shared with scanners, so vetted plugins skip the child.
    // Created in start(), never in tests.
    std::shared_ptr<PluginVettingCache> pluginVettingCache;

    JUCE_DECLARE_NON_COPYABLE (PluginBridge)
};

} // namespace loom
