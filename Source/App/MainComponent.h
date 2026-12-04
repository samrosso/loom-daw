#pragma once

#include "AppSettings.h"
#include "LoomAudioEngine.h"
#include "ProjectController.h"
#include "SamplePreviewPlayer.h"
#include "WebAssetProvider.h"
#include "Bridge/BridgeModule.h"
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
    Hosts the web UI and the real audio device, and owns the native bridge.

    The bridge is split by domain into BridgeModules (Source/App/Bridge/):
    graph edits, per-node edits, recording, transport and arrangement,
    plugins, files, settings, MIDI, project file, window chrome and the live
    node readouts. Each module registers its own native functions, owns the
    state only it uses, and does its own share of the 30Hz tick. This class
    only wires them together: it owns the shared engine objects every module
    reaches through BridgeContext, builds the WebView from every module's
    functions, and runs the tick that calls each module in turn.

    §4.1: deviceManager opens the system's default device and drives
    audioEngine, which forwards each callback into
    controller.getAudioProcessorGraph().processBlock(). The device stays
    open for the app's whole life, feeding the graph every callback
    regardless of transport state, so hosted plugins keep processing
    continuously (§2.3). Play/Stop only gate TransportState's own flag.

    §6.1: push events exist because a plugin's own GUI, host automation, a
    MIDI controller or the audio thread can change state the frontend didn't
    initiate, which store.ts's pull-after-mutate design has no other way to
    learn about.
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

    /// Message thread, once the page has its graph.
    std::function<void()> onFrontendReady;

    /// Message thread, around a load the user started in this window.
    std::function<void (const juce::String& name)> onProjectLoadStarting;
    std::function<void (bool ok)> onProjectLoadEnded;

    /** Every way out of Loom lands here: the window's close, Alt+F4, the
        toolbar's close button and a Windows shutdown or logoff. With no
        unsaved changes it calls `quitApp` right away. Otherwise it asks
        Save, Don't Save or Cancel and calls `quitApp` only once the user
        lets it go. `promptClosed` runs whenever a prompt ends without
        quitting. A second request while one is open is ignored. */
    void requestQuit (std::function<void()> quitApp, std::function<void()> promptClosed);

    [[nodiscard]] bool hasUnsavedChanges() const noexcept { return controller.isDirty(); }

    /** The session is ending with unsaved changes and the user did not
        answer the prompt. Writes the project to a new recovery file, never
        over the user's own one. Returns that file, or {} on failure. */
    juce::File saveRecoveryCopy();

private:
    void answerQuitPrompt (int button);
    void finishQuitFlow (bool quit);

    std::function<void()> quitAppFn, quitPromptClosedFn;
    bool quitFlowActive = false;
    std::unique_ptr<juce::FileChooser> quitSaveChooser;

    juce::WebBrowserComponent::Options buildOptions();

    // ~30Hz: polls every node's live state once, then hands it to each
    // module's tick in a fixed order. Everything pushed in between is
    // coalesced into one "tick-batch" emission (see BridgeEvents).
    //
    // Perf debug instrumentation, chasing reports of the UI freezing or
    // stuttering on large graphs. Two signals, both logged to loom.log only
    // past a threshold so a healthy session stays quiet:
    //   "PERF stall": the gap since the previous tick's start was much more
    //   than the ~33ms a 30Hz timer implies. The message thread was blocked
    //   on something else between ticks (a slow bridge call, layout, WebView2).
    //   "PERF slow tick": this tick's own work took too long, broken down
    //   per module section alongside the current node/edge count.
    void timerCallback() override;

    // Declaration order matters: audioEngine binds a reference into
    // controller's graph (and into samplePreviewPlayer too), and
    // deviceManager's audio callback fires as soon as addAudioCallback()
    // runs, so controller, samplePreviewPlayer and audioEngine must all be
    // fully constructed before deviceManager can be touched.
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

    // Every module after `context`, which they bind. Their native functions
    // capture `this`, so they must outlive webBrowser: declared before it,
    // destroyed after it.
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

    std::unique_ptr<juce::WebBrowserComponent> webBrowser;

    // Previous tick's hi-res start timestamp, for the "PERF stall" check.
    // 0.0 until the first tick, so no stall check fires before then.
    double lastTimerTickStartMs = 0.0;

    // Ticks since the tick batch last forgot what it sent. The batch's
    // identical-payload skip is stateful, so a frontend that somehow missed
    // an emission would stay stale until that value next changed; re-sending
    // everything once a second bounds that rather than relying on every
    // load/undo path remembering to invalidate.
    int ticksSinceBatchResync = 0;
    static constexpr int batchResyncTicks = 30;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};

} // namespace loom
