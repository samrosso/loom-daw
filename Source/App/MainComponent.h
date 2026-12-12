#pragma once

#include "AppSettings.h"
#include "LoomAudioEngine.h"
#include "ProjectController.h"
#include "SamplePreviewPlayer.h"
#include "WebAssetProvider.h"
#include "Bridge/BridgeModule.h"
#include "Bridge/ControlApiBridge.h"
#include "Bridge/FilesBridge.h"
#include "Bridge/GraphBridge.h"
#include "Bridge/LiveStateBridge.h"
#include "Bridge/MidiBridge.h"
#include "Bridge/NodeEditBridge.h"
#include "Bridge/PluginBridge.h"
#include "Bridge/ProjectBridge.h"
#include "Bridge/RecordingBridge.h"
#include "Bridge/SettingsBridge.h"
#include "Bridge/SyncBridge.h"
#include "Bridge/TransportBridge.h"
#include "Bridge/WindowBridge.h"

#include <juce_gui_extra/juce_gui_extra.h>

namespace loom
{

/**
    Hosts the web UI and audio device, owns the bridge.

    Bridge domains live in BridgeModules, Source/App/Bridge/.
    This class owns shared objects and runs the tick.

    §4.1: the device stays open for the app's life.
    So plugins process continuously, playing or not.

    §6.1: push events cover changes the UI didn't initiate.
*/
class MainComponent final : public juce::Component,
                            private juce::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void resized() override;

    // Double-click-to-open, see ProjectBridge::openProjectFileFromShell.
    void openProjectFileFromShell (const juce::File& file, bool coldStart);

    /// Keeps the page's size across window moves. Release applies.
    void holdWebViewBounds (bool held);

    /// Message thread, once the page has its graph.
    std::function<void()> onFrontendReady;

    /// Message thread, around a user-started load here.
    std::function<void (const juce::String& name)> onProjectLoadStarting;
    std::function<void (bool ok)> onProjectLoadEnded;

    /** Every way out of Loom lands here.
        Prompts when there are unsaved changes.
        `promptClosed` runs if a prompt ends without quitting.
        Requests while one is open are ignored. */
    void requestQuit (std::function<void()> quitApp, std::function<void()> promptClosed);

    [[nodiscard]] bool hasUnsavedChanges() const noexcept { return controller.isDirty(); }

    /** Writes unsaved work to a new recovery file.
        Never overwrites. Returns {} on failure. */
    juce::File saveRecoveryCopy();

private:
    void answerQuitPrompt (int button);
    void finishQuitFlow (bool quit);

    std::function<void()> quitAppFn, quitPromptClosedFn;
    bool quitFlowActive = false;
    std::unique_ptr<juce::FileChooser> quitSaveChooser;

    juce::WebBrowserComponent::Options buildOptions();

    // ~30Hz: polls once, then ticks each module.
    // Pushes are batched into one "tick-batch".
    // Logs "PERF stall" and "PERF slow tick" past thresholds.
    void timerCallback() override;

    // Order matters: audioEngine references controller and
    // samplePreviewPlayer. Construct all before deviceManager.
    ProjectController controller;
    SamplePreviewPlayer samplePreviewPlayer;
    LoomAudioEngine audioEngine { controller.getAudioProcessorGraph(), controller.getTransportState(),
                                  controller.getModulationRouter(), samplePreviewPlayer };
    juce::AudioDeviceManager deviceManager;

    // Machine-level settings, persisted per user, read by most modules.
    AppSettings appSettings;

    WebAssetProvider assetProvider;

    BridgeEvents events;
    BridgeContext context { controller, appSettings, deviceManager, audioEngine, samplePreviewPlayer, events, *this };

    // Modules capture `this`, so declare before webBrowser.
    GraphBridge graphBridge { context };
    NodeEditBridge nodeEditBridge { context };
    RecordingBridge recordingBridge { context };
    TransportBridge transportBridge { context };
    PluginBridge pluginBridge { context };
    FilesBridge filesBridge { context };
    SettingsBridge settingsBridge { context };
    MidiBridge midiBridge { context };
    ProjectBridge projectBridge { context };
    WindowBridge windowBridge { context };
    LiveStateBridge liveStateBridge { context };
    SyncBridge syncBridge { context };
    ControlApiBridge controlApiBridge { context };

    std::unique_ptr<juce::WebBrowserComponent> webBrowser;
    bool webViewBoundsHeld = false;

    // For "PERF stall". 0.0 until the first tick.
    double lastTimerTickStartMs = 0.0;

    // Ticks since the batch last forgot sent values.
    int ticksSinceBatchResync = 0;
    static constexpr int batchResyncTicks = 30;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};

} // namespace loom
