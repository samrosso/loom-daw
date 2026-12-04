#include "MainComponent.h"
#include "FactoryPresets.h"
#include "PresetListing.h"

#include <vector>

namespace loom
{

// The resource provider is only compiled in when JUCE_USE_WIN_WEBVIEW2 is set
// (juce_WebBrowserComponent.h:40). That comes from
// JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1 in CMakeLists.txt. Assert it here
// so a broken WebView2 configuration fails with this message rather than a
// confusing "no member named withResourceProvider".
static_assert (JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE,
               "WebBrowserComponent resource provider unavailable. On Windows this needs "
               "JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1 and NEEDS_WEBVIEW2 TRUE — see CMakeLists.txt.");

namespace
{
    constexpr double kPerfStallGapWarnMs = 66.0;  // 2x the ~33ms 30Hz budget
    constexpr double kPerfSlowTickWarnMs = 8.0;   // a quarter of the budget
}

MainComponent::MainComponent()
{
    // Tick order, the order the single timer used to push in. Order also
    // decides registration and projectChanged order, neither of which
    // depends on it.
    context.modules = { &pluginBridge, &syncBridge, &transportBridge, &projectBridge, &liveStateBridge, &filesBridge,
                        &midiBridge, &windowBridge, &settingsBridge, &graphBridge, &nodeEditBridge,
                        &recordingBridge };
    context.frontendReady = [this] { if (onFrontendReady) onFrontendReady(); };
    context.projectLoadStarting = [this] (const juce::String& name) { if (onProjectLoadStarting) onProjectLoadStarting (name); };
    context.projectLoadEnded = [this] (bool ok) { if (onProjectLoadEnded) onProjectLoadEnded (ok); };

    // GUI startup only, never --run-tests: the test runner must not write
    // into the real user preset folder. After the first launch this is one
    // manifest read.
    if (const auto seeded = seedFactoryPresets (presetsRootFolder()); seeded > 0)
        juce::Logger::writeToLog ("MainComponent: seeded " + juce::String (seeded) + " factory presets");

    // General settings: a fresh ProjectController() constructs at the
    // TransportState/ProjectState-internal 120.0 hardcoded default. This
    // overrides that with whatever the user configured in Settings, before
    // anything else touches tempo. A project loaded from disk overrides this
    // again with its saved tempo, so this only sticks for a genuinely
    // new/unsaved project.
    controller.setTempo (appSettings.getDefaultTempo());

    webBrowser = std::make_unique<juce::WebBrowserComponent> (buildOptions());
    events.setBrowser (webBrowser.get());
    context.browser = webBrowser.get();
    // Before the first navigation, so the UI never flashes at 100% first.
    webBrowser->setZoomFactor (appSettings.getPageZoom());
    addAndMakeVisible (*webBrowser);

    // The JUCE-side JavaScript that backs getNativeFunction() is injected on
    // the first document load, so this call has to happen before any
    // emitEvent from C++ (juce_WebBrowserComponent.h:640-643).
    //
    // LOOM_SELFTEST=1 in the environment appends ?selftest=1, which
    // ui/src/SelfTestPanel.tsx checks on mount to drive a scripted sequence
    // of real bridge calls and render its own pass/fail report — the
    // frontend half of scripts/selftest.ps1's verification.
    // WebAssetProvider::operator() strips everything from "?" onward before
    // resolving a file, so this query string can't break asset serving.
    // LOOM_SHOT=<set> appends ?shot=<set> instead: ui/src/ShotDirector.tsx
    // steps through every node family, editor and dialog for
    // scripts/shots.ps1 ("1"), or one named set only (e.g. "meter").
    auto url = juce::WebBrowserComponent::getResourceProviderRoot();
    if (juce::SystemStats::getEnvironmentVariable ("LOOM_SELFTEST", {}).isNotEmpty())
        url += "?selftest=1";
    else if (const auto shot = juce::SystemStats::getEnvironmentVariable ("LOOM_SHOT", {}); shot.isNotEmpty())
        url += "?shot=" + juce::URL::addEscapeChars (shot, true);

    juce::Logger::writeToLog ("MainComponent: navigating to " + url);
    webBrowser->goToURL (url);

    settingsBridge.start();
    midiBridge.start();

    // 30Hz matches §6.1's "throttled to ~30-60Hz" for pushed events.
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

// WebView2 runs one browser process per user data folder, and a second Loom
// joining it can't pass its own browser arguments (an agent's CDP port).
// LOOM_WEBVIEW2_DATA_DIR gives a script-launched GUI its own profile
// (scripts/lib/LoomRun.ps1).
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
            .withUserDataFolder (webViewDataFolder()))
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden();

   #if defined (LOOM_DEV_SERVER_ORIGIN)
    // Opt-in (-DLOOM_DEV_SERVER=ON). Adds Access-Control-Allow-Origin for the
    // Vite dev server so UI changes hot-reload into the native window.
    options = options.withResourceProvider (std::ref (assetProvider), juce::String (LOOM_DEV_SERVER_ORIGIN));
    juce::Logger::writeToLog ("MainComponent: dev server origin allowed: " LOOM_DEV_SERVER_ORIGIN);
   #else
    options = options.withResourceProvider (std::ref (assetProvider));
   #endif

    NativeFunctionRegistrar registrar (options);
    for (auto* module : context.modules)
        module->registerFunctions (registrar);

    return options;
}

void MainComponent::resized()
{
    if (webBrowser != nullptr)
        webBrowser->setBounds (getLocalBounds());
}

void MainComponent::openProjectFileFromShell (const juce::File& file, bool coldStart)
{
    projectBridge.openProjectFileFromShell (file, coldStart);
}

void MainComponent::requestQuit (std::function<void()> quitApp, std::function<void()> promptClosed)
{
    if (quitFlowActive)
        return;

    // Scripted runs (scripts/lib/LoomRun.ps1) close Loom with WM_CLOSE and
    // must never wait on a prompt nobody will answer.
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

    // DESIGN NOTE: a native Windows task dialog, not the frontend's
    // confirmDialog. A shutdown can arrive while the page is busy or still
    // loading, and the dialog must work without it.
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
            finishQuitFlow (true);
            return;
        }

        juce::Logger::writeToLog ("Quit: saving " + file.getFullPathName() + " failed, staying open");
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Loom",
                                                "Could not save " + file.getFullPathName() + ". Loom stays open.");
        finishQuitFlow (false);
    };

    // Ctrl+S's rule (ProjectBridge::handleSaveProject): a project with a
    // file saves in place, an untitled one asks where.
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
    // Beside the project when it has a file, so the user finds it there.
    // An untitled project goes where an untitled project's takes go
    // (recordingsFolderForCurrentProject's per-machine root).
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

    // Everything pushed below is batched until flushTick(). Periodically
    // forgetting what was already sent re-sends the lot once a second,
    // bounding how long a frontend could stay stale on a value that stopped
    // changing.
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

    // The debug overlay's read of this same instrumentation, see
    // SettingsBridge::handleGetDebugStats. Slowest section rather than the
    // whole breakdown: the overlay has one line for it, and "which push is
    // costing the tick" is the only question worth answering at a glance.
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
