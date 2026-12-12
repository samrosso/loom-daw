#include "MainComponent.h"
#include "FactoryPresets.h"
#include "PresetListing.h"

#include <vector>

namespace loom
{

// Fails clearly if WebView2 static linking is misconfigured.
// See CMakeLists.txt's JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING.
static_assert (JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE,
               "WebBrowserComponent resource provider unavailable. On Windows this needs "
               "JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1 and NEEDS_WEBVIEW2 TRUE — see CMakeLists.txt.");

namespace
{
    constexpr double kPerfStallGapWarnMs = 66.0;  // 2x the ~33ms 30Hz budget.
    constexpr double kPerfSlowTickWarnMs = 8.0;   // a quarter of the budget.
}

MainComponent::MainComponent()
{
    // Tick order.
    context.modules = { &pluginBridge, &syncBridge, &transportBridge, &projectBridge, &liveStateBridge, &filesBridge,
                        &midiBridge, &windowBridge, &settingsBridge, &graphBridge, &nodeEditBridge,
                        &recordingBridge, &controlApiBridge };
    context.frontendReady = [this] { if (onFrontendReady) onFrontendReady(); };
    context.projectLoadStarting = [this] (const juce::String& name) { if (onProjectLoadStarting) onProjectLoadStarting (name); };
    context.projectLoadEnded = [this] (bool ok) { if (onProjectLoadEnded) onProjectLoadEnded (ok); };

    // GUI only: tests must not touch real presets.
    if (const auto seeded = seedFactoryPresets (presetsRootFolder()); seeded > 0)
        juce::Logger::writeToLog ("MainComponent: seeded " + juce::String (seeded) + " factory presets");

    // Settings' default tempo. Loaded projects override it.
    // newProject, since setTempo would mark it unsaved.
    controller.newProject (appSettings.getDefaultTempo());

    webBrowser = std::make_unique<juce::WebBrowserComponent> (buildOptions());
    events.setBrowser (webBrowser.get());
    context.browser = webBrowser.get();
    // Before first navigation, so 100% never flashes.
    webBrowser->setZoomFactor (appSettings.getPageZoom());
    addAndMakeVisible (*webBrowser);

    // JUCE's JS injects on first load, before any emitEvent.
    //
    // LOOM_SELFTEST=1 appends ?selftest=1 for SelfTestPanel.tsx.
    // LOOM_SHOT=<set> appends ?shot=<set> for ShotDirector.tsx.
    // WebAssetProvider strips query strings.
    auto url = juce::WebBrowserComponent::getResourceProviderRoot();
   #if defined (LOOM_ALLOW_UI_DEV_URL)
    // LOOM_UI_DEV_URL points at a Vite dev server for hot reload.
    // Loopback only. scripts/dev.ps1 sets it.
    if (const auto devUrl = juce::SystemStats::getEnvironmentVariable ("LOOM_UI_DEV_URL", {});
        devUrl.startsWith ("http://localhost:") || devUrl.startsWith ("http://127.0.0.1:"))
        url = devUrl;
   #endif
    if (juce::SystemStats::getEnvironmentVariable ("LOOM_SELFTEST", {}).isNotEmpty())
        url += "?selftest=1";
    else if (const auto shot = juce::SystemStats::getEnvironmentVariable ("LOOM_SHOT", {}); shot.isNotEmpty())
        url += "?shot=" + juce::URL::addEscapeChars (shot, true);

    juce::Logger::writeToLog ("MainComponent: navigating to " + url);
    webBrowser->goToURL (url);

    settingsBridge.start();
    midiBridge.start();
    controlApiBridge.start();

    // §6.1: pushed events throttle to ~30-60Hz.
    startTimerHz (30);

    pluginBridge.start();

    setSize (1280, 720);
}

MainComponent::~MainComponent()
{
    stopTimer();

    deviceManager.removeAudioCallback (&audioEngine);
    deviceManager.closeAudioDevice();
}

// A shared user data folder blocks custom browser args.
// LOOM_WEBVIEW2_DATA_DIR gives script runs their own.
static juce::File webViewDataFolder()
{
    const auto overridePath = juce::SystemStats::getEnvironmentVariable ("LOOM_WEBVIEW2_DATA_DIR", {});
    if (juce::File::isAbsolutePath (overridePath))
        return juce::File (overridePath);

    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LoomWebView2");
}

juce::WebBrowserComponent::Options MainComponent::buildOptions()
{
    auto options = juce::WebBrowserComponent::Options{}
        .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
        .withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2{}
            .withUserDataFolder (webViewDataFolder())
            // Unpainted areas default to white.
            .withBackgroundColour (juce::Colour (0xff0a0a0a)))
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden();

   #if defined (LOOM_DEV_SERVER_ORIGIN)
    // Opt-in LOOM_DEV_SERVER: CORS for Vite hot reload.
    options = options.withResourceProvider (std::ref (assetProvider), juce::String (LOOM_DEV_SERVER_ORIGIN));
    juce::Logger::writeToLog ("MainComponent: dev server origin allowed: " LOOM_DEV_SERVER_ORIGIN);
   #else
    options = options.withResourceProvider (std::ref (assetProvider));
   #endif

    NativeFunctionRegistrar registrar (options, context.commands);
    for (auto* module : context.modules)
        module->registerFunctions (registrar);

    return options;
}

void MainComponent::resized()
{
    if (webBrowser != nullptr && ! webViewBoundsHeld)
        webBrowser->setBounds (getLocalBounds());
}

void MainComponent::holdWebViewBounds (bool held)
{
    webViewBoundsHeld = held;

    if (! held)
        resized();
}

void MainComponent::openProjectFileFromShell (const juce::File& file, bool coldStart)
{
    projectBridge.openProjectFileFromShell (file, coldStart);
}

void MainComponent::requestQuit (std::function<void()> quitApp, std::function<void()> promptClosed)
{
    if (quitFlowActive)
        return;

    // Scripted runs must never wait on a prompt.
    const bool promptDisabled = juce::SystemStats::getEnvironmentVariable ("LOOM_NO_QUIT_PROMPT", {}).isNotEmpty();

    if (! controller.isDirty() || promptDisabled)
    {
        if (quitApp != nullptr)
            quitApp();
        return;
    }

    quitFlowActive = true;
    quitAppFn = std::move (quitApp);
    quitPromptClosedFn = std::move (promptClosed);

    const auto file = controller.getCurrentProjectFile();
    const auto name = file == juce::File{} ? juce::String ("this untitled project") : file.getFileName();

    // DESIGN NOTE: native task dialog. The page may
    // be busy or loading at shutdown.
    const auto options = juce::MessageBoxOptions()
                             .withIconType (juce::MessageBoxIconType::WarningIcon)
                             .withTitle ("Loom")
                             .withMessage ("Save changes to " + name + " before closing?")
                             .withButton ("Save")
                             .withButton ("Don't Save")
                             .withButton ("Cancel")
                             .withAssociatedComponent (this);

    juce::NativeMessageBox::showAsync (options, [safe = juce::Component::SafePointer<MainComponent> (this)] (int button)
    {
        if (safe != nullptr)
            safe->answerQuitPrompt (button);
    });
}

void MainComponent::answerQuitPrompt (int button)
{
    juce::Logger::writeToLog ("Quit prompt answered: button " + juce::String (button));

    if (button == 1)
    {
        finishQuitFlow (true);
        return;
    }

    if (button != 0)
    {
        finishQuitFlow (false);
        return;
    }

    const auto saveAndQuit = [this] (const juce::File& file)
    {
        if (controller.saveProjectToFile (file))
        {
            appSettings.addRecentProject (file.getFullPathName());
            finishQuitFlow (true);
            return;
        }

        juce::Logger::writeToLog ("Quit: saving " + file.getFullPathName() + " failed, staying open");
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Loom",
                                                "Could not save " + file.getFullPathName() + ". Loom stays open.");
        finishQuitFlow (false);
    };

    // Same rule as Ctrl+S, see handleSaveProject.
    const auto current = controller.getCurrentProjectFile();
    if (current != juce::File{} && current.getParentDirectory().isDirectory())
    {
        saveAndQuit (current);
        return;
    }

    quitSaveChooser = std::make_unique<juce::FileChooser> ("Save Loom project...", current, "*.loomproj");
    const auto flags = juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting;
    quitSaveChooser->launchAsync (flags, [safe = juce::Component::SafePointer<MainComponent> (this), saveAndQuit]
                                         (const juce::FileChooser& chooser)
    {
        if (safe == nullptr)
            return;

        auto file = chooser.getResult();
        if (file == juce::File{})
        {
            safe->finishQuitFlow (false);
            return;
        }

        if (! file.hasFileExtension ("loomproj"))
            file = file.withFileExtension ("loomproj");
        saveAndQuit (file);
    });
}

void MainComponent::finishQuitFlow (bool quit)
{
    quitFlowActive = false;
    auto quitApp = std::exchange (quitAppFn, nullptr);
    auto promptClosed = std::exchange (quitPromptClosedFn, nullptr);

    if (quit)
    {
        if (quitApp != nullptr)
            quitApp();
    }
    else if (promptClosed != nullptr)
    {
        promptClosed();
    }
}

juce::File MainComponent::saveRecoveryCopy()
{
    // Beside the project, else where untitled takes go.
    const auto current = controller.getCurrentProjectFile();
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S");
    const auto folder = current != juce::File{} && current.getParentDirectory().isDirectory()
                            ? current.getParentDirectory()
                            : juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                  .getChildFile ("Loom").getChildFile ("Recovered Projects");
    const auto stem = current != juce::File{} ? current.getFileNameWithoutExtension() : juce::String ("Untitled");

    if (! folder.createDirectory())
        return {};

    const auto file = folder.getNonexistentChildFile (stem + " (recovered " + stamp + ")", ".loomproj", false);
    return controller.saveProjectToFile (file) ? file : juce::File{};
}

void MainComponent::timerCallback()
{
    std::vector<BridgeTick::Mark> marks;
    marks.reserve (40);
    marks.push_back ({ "start", juce::Time::getMillisecondCounterHiRes() });

    const auto graphSize = [this]
    {
        return " nodes=" + juce::String ((int) controller.getGraphModel().getAllNodes().size())
             + " edges=" + juce::String ((int) controller.getGraphModel().getAllEdges().size());
    };

    if (lastTimerTickStartMs > 0.0)
    {
        const auto gapMs = marks.back().ms - lastTimerTickStartMs;
        context.tickStats.gapMs = gapMs;
        if (gapMs > kPerfStallGapWarnMs)
            juce::Logger::writeToLog ("PERF stall: message thread blocked " + juce::String (gapMs, 1)
                + "ms between timer ticks (expected ~33ms) -" + graphSize());
    }
    lastTimerTickStartMs = marks.back().ms;

    // Resends everything once a second, bounding staleness.
    bool forgetSent = false;
    if (++ticksSinceBatchResync >= batchResyncTicks)
    {
        ticksSinceBatchResync = 0;
        forgetSent = true;
    }
    events.beginTick (forgetSent);

    const auto nodeState = controller.pollAllNodeState();
    marks.push_back ({ "pollAllNodeState", juce::Time::getMillisecondCounterHiRes() });

    BridgeTick tick (nodeState, ticksSinceBatchResync, marks);
    for (auto* module : context.modules)
        module->tick (tick);

    events.flushTick();
    tick.mark ("emitBatch");

    const auto totalMs = marks.back().ms - marks.front().ms;

    // For the debug overlay: just the slowest section.
    auto& stats = context.tickStats;
    stats.totalMs = totalMs;
    stats.slowestMs = 0.0;
    stats.slowestSection = "";
    for (size_t i = 1; i < marks.size(); ++i)
    {
        const auto sectionMs = marks[i].ms - marks[i - 1].ms;
        if (sectionMs > stats.slowestMs)
        {
            stats.slowestMs = sectionMs;
            stats.slowestSection = marks[i].label;
        }
    }

    if (totalMs > kPerfSlowTickWarnMs)
    {
        juce::String breakdown;
        for (size_t i = 1; i < marks.size(); ++i)
            breakdown << marks[i].label << "=" << juce::String (marks[i].ms - marks[i - 1].ms, 2) << "ms ";

        juce::Logger::writeToLog ("PERF slow tick: total=" + juce::String (totalMs, 2) + "ms" + graphSize()
                                  + " | " + breakdown);
    }
}

} // namespace loom
