#include "AppSettings.h"
#include "DebugLogging.h"
#include "FileAssociation.h"
#include "LoomAudioEngine.h"
#include "LoomSplash.h"
#include "MainComponent.h"
#include "WebView2Runtime.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Nodes/GainProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/SineSourceProcessor.h"
#include "../PluginHosting/PluginHost.h"
#include "../PluginHosting/PluginSandboxWorker.h"

#include <juce_gui_extra/juce_gui_extra.h>

// CRT report knobs and SetErrorMode have no JUCE wrapper.
// windows.h is needed in all builds for sessionEndProc.
#if JUCE_DEBUG && JUCE_WINDOWS
 #include <cstdint>
 #include <cstdlib>
 #include <crtdbg.h>
 #include <exception>
#endif
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <dwmapi.h>
 #pragma comment (lib, "dwmapi")
#endif

namespace loom
{

class LoomApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "Loom"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }

    // Scan, sandbox and headless launches must not forward.
    // Forwarded tests falsely passed.
    // Checked via getCommandLineParameterArray(), before initialise().
    // Sandbox workers get one "--<uniqueId>:<pipeName>" token.
    // So match it with startsWith.
    // LOOM_ALLOW_SECOND_INSTANCE lets scripts run their own GUI.
    bool moreThanOneInstanceAllowed() override
    {
        if (juce::SystemStats::getEnvironmentVariable ("LOOM_ALLOW_SECOND_INSTANCE", {}).isNotEmpty())
            return true;

        const auto args = getCommandLineParameterArray();
        if (args.contains ("--scan-plugin"))
            return true;

        for (const auto& arg : args)
            if (arg.startsWith ("--" + sandbox::commandLineUniqueID + ":")
                || arg.startsWith ("--run-tests") || arg == "--audio-selftest")
                return true;

        return false;
    }

    void initialise (const juce::String& commandLine) override
    {
        // Set up logging first. Read AppSettings from disk,
        // since MainComponent doesn't exist yet.
        setFileLoggingEnabled (AppSettings().isDebugLoggingEnabled());

       #if JUCE_DEBUG && JUCE_WINDOWS
        silenceCrtCrashDialogs();
       #endif

        juce::Logger::writeToLog ("Loom " + getApplicationVersion() + " starting");

        if (commandLine.contains ("--run-tests"))
        {
            runUnitTests();
            return;
        }

        if (commandLine.contains ("--audio-selftest"))
        {
            runAudioSelfTest();
            return;
        }

        if (commandLine.contains ("--scan-plugin"))
        {
            runScanPlugin();
            return;
        }

        if (commandLine.contains ("--" + sandbox::commandLineUniqueID + ":"))
        {
            // No quit(): stays alive until the coordinator disconnects.
            runPluginSandboxWorker (commandLine, sandboxWorker);
            return;
        }

        // GUI only. Must precede MainComponent's browser.
        if (! webview2::ensureRuntimeAvailable())
        {
            setApplicationReturnValue (1);
            quit();
            return;
        }

        splashStartMs = juce::Time::getMillisecondCounter();
        splash = std::make_unique<LoomSplash>();
        splash->setStage ("Starting audio engine", 0.05f, 0.42f);

        mainWindow = std::make_unique<MainWindow> (getApplicationName(), [this] { revealMainWindow(); });

        // Double-clicked .loomproj, see FileAssociation.h.
        if (const auto project = fileassoc::findProjectFileArgument (getCommandLineParameterArray());
            project != juce::File{})
        {
            splash->setStage ("Opening " + project.getFileNameWithoutExtension(), 0.45f, 0.58f);
            mainWindow->openProjectFile (project, true);
        }

        splash->setStage ("Loading interface", 0.6f, 0.92f);
        armRevealFallback();

        // Set after the cold-start open, which already has the splash.
        if (auto* content = mainWindow->getMainComponent())
        {
            content->onProjectLoadStarting = [this] (const juce::String& name) { beginProjectSwitch (name); };
            content->onProjectLoadEnded = [this] (bool ok) { endProjectSwitch (ok); };
        }
    }

    void beginProjectSwitch (const juce::String& name)
    {
        if (splash != nullptr || mainWindow == nullptr)
            return;

        splashStartMs = juce::Time::getMillisecondCounter();
        revealing = false;
        mainWindow->hideForProjectSwitch();
        splash = std::make_unique<LoomSplash>();
        splash->setStage ("Opening " + name, 0.05f, 0.7f);
        armRevealFallback();
    }

    void endProjectSwitch (bool ok)
    {
        if (splash == nullptr)
            return;

        // A failed load reports nothing back, so reveal at once.
        if (ok)
            splash->setStage ("Loading interface", 0.75f, 0.95f);
        else
            revealMainWindow();
    }

    // Shows Loom even if the page never reports ready.
    void armRevealFallback()
    {
        juce::Timer::callAfterDelay (20000, [this, generation = ++splashGeneration]
        {
            if (generation == splashGeneration)
                revealMainWindow();
        });
    }

    void revealMainWindow()
    {
        if (splash == nullptr || revealing)
            return;

        revealing = true;
        splash->finish ([this]
        {
            if (mainWindow != nullptr)
                mainWindow->reveal();

            splash.reset();

            // Scripts wait for this line, so it follows reveal.
            juce::Logger::writeToLog ((startupDone ? "Project switch" : "Startup") + juce::String (": UI ready after ")
                                      + juce::String (juce::Time::getMillisecondCounter() - splashStartMs) + " ms");
            startupDone = true;
        });
    }

    // Second launches forward here. Open their project,
    // avoiding two Looms fighting over audio.
    void anotherInstanceStarted (const juce::String& commandLine) override
    {
        if (mainWindow == nullptr)
            return;

        const auto project = fileassoc::findProjectFileArgument (commandLine);
        if (project == juce::File{})
            return;

        if (splash == nullptr)
            mainWindow->toFront (true);

        mainWindow->openProjectFile (project, false);
    }

    void shutdown() override
    {
        splash.reset();
        mainWindow.reset();
        sandboxWorker.reset();
        juce::Logger::writeToLog ("Loom shutting down");
        setFileLoggingEnabled (false);
    }

    // All quits go through requestQuit's unsaved prompt.
    void systemRequestedQuit() override
    {
        if (mainWindow == nullptr)
        {
            quit();
            return;
        }

        mainWindow->requestQuit();
    }

private:
    /** Headless test entry point, see scripts/test.ps1.
        Failures set a non-zero exit code ourselves. */
    void runUnitTests()
    {
        juce::UnitTestRunner runner;
        runner.setAssertOnFailure (false);

        // --render-threads=N runs the suite forced parallel.
        const auto threadsArg = getCommandLineParameters().fromFirstOccurrenceOf ("--render-threads=", false, false)
                                    .upToFirstOccurrenceOf (" ", false, false);
        if (threadsArg.isNotEmpty())
        {
            const int threads = threadsArg == "auto" ? AppSettings::resolveAudioThreadCount (0) : threadsArg.getIntValue();
            render::ParallelGraphRenderer::setTestDefaults (threads, true);
            std::cout << "Rendering with " << threads << " threads, forced parallel" << std::endl;
        }

        // --run-tests=Name1,Name2 filters to those classes.
        const auto filterArg = getCommandLineParameterArray().joinIntoString (" ")
                                   .fromFirstOccurrenceOf ("--run-tests=", false, false)
                                   .upToFirstOccurrenceOf (" ", false, false);
        if (filterArg.isNotEmpty())
        {
            const auto names = juce::StringArray::fromTokens (filterArg, ",", "");
            juce::Array<juce::UnitTest*> selected;
            for (auto* test : juce::UnitTest::getAllTests())
                if (names.contains (test->getName()))
                    selected.add (test);
            runner.runTests (selected);
        }
        else
        {
            runner.runAllTests();
        }

        int failures = 0;
        int total    = 0;

        for (int i = 0; i < runner.getNumResults(); ++i)
        {
            if (const auto* result = runner.getResult (i))
            {
                failures += result->failures;
                total    += result->passes + result->failures;

                // Echo to stdout too; loom.log may be off.
                if (result->failures > 0)
                    for (const auto& message : result->messages)
                        std::cout << "!!! " << result->unitTestName << " / " << result->subcategoryName
                                  << ": " << message << std::endl;
            }
        }

        const auto summary = "Unit tests: " + juce::String (total - failures) + "/" + juce::String (total)
                           + " passed across " + juce::String (runner.getNumResults()) + " test group(s)";

        juce::Logger::writeToLog (summary);
        std::cout << summary << std::endl;

        setApplicationReturnValue (failures > 0 ? 1 : 0);
        quit();
    }

    /**
        Live-device selftest, see scripts/audio-selftest.ps1.
        Proves a real device opens and callbacks keep running.

        Builds Sine -> Gain -> Output directly.
        SineSourceProcessor isn't a bridge NodeKind.
    */
    void runAudioSelfTest()
    {
        // Uses this machine's Audio threads setting, like the app.
        LoomProcessorGraph graph;
        graph.getRenderer().setThreadCount (AppSettings::resolveAudioThreadCount (AppSettings().getAudioThreadCount()));
        auto* sine = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.2f)).get();
        auto* gain = graph.addNode (std::make_unique<GainProcessor>()).get();
        auto* out = graph.addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                                        juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode))
                        .get();

        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { sine->nodeID, ch }, { gain->nodeID, ch } });
            graph.addConnection ({ { gain->nodeID, ch }, { out->nodeID, ch } });
        }

        dynamic_cast<ParameterizedNode*> (gain->getProcessor())->setParamValue (1, 0.6f);

        TransportState transport;   // standalone graph has no GraphModel.
        ModulationRouter router;    // unused, no Control edges here.
        SamplePreviewPlayer previewPlayer;   // unused, nothing to preview.
        LoomAudioEngine engine (graph, transport, router, previewPlayer);
        juce::AudioDeviceManager deviceManager;
        const auto openError = deviceManager.initialiseWithDefaultDevices (0, 2);

        if (openError.isNotEmpty())
        {
            report ("AUDIO_SELFTEST FAIL: could not open a device - " + openError);
            setApplicationReturnValue (1);
            quit();
            return;
        }

        deviceManager.addAudioCallback (&engine);

        auto* device = deviceManager.getCurrentAudioDevice();

        if (device == nullptr)
        {
            report ("AUDIO_SELFTEST FAIL: no current device after a successful initialise");
            deviceManager.removeAudioCallback (&engine);
            setApplicationReturnValue (1);
            quit();
            return;
        }

        report ("AUDIO_SELFTEST PASS: device=\"" + device->getName() + "\" sampleRate="
               + juce::String (device->getCurrentSampleRate()) + " bufferSize="
               + juce::String (device->getCurrentBufferSizeSamples()));

        // Run a while: callbacks must keep firing.
        juce::Thread::sleep (2000);

        deviceManager.removeAudioCallback (&engine);
        deviceManager.closeAudioDevice();

        setApplicationReturnValue (0);
        quit();
    }

    /**
        Isolated scan child: one plugin, then exit.
        0 means safe to load, 1 graceful failure.
        A crash gives PluginScanner an abnormal exit code.
        No GUI, audio or ProjectController.
    */
    void runScanPlugin()
    {
        const auto args = getCommandLineParameterArray();   // ["--scan-plugin", "<path>", "<format>", "<descFile>"?].
        const auto pathArgIndex = args.indexOf ("--scan-plugin") + 1;
        const auto formatArgIndex = pathArgIndex + 1;

        if (pathArgIndex <= 0 || formatArgIndex >= args.size())
        {
            report ("SCAN_PLUGIN FAIL: expected --scan-plugin <path> <format>");
            setApplicationReturnValue (1);
            quit();
            return;
        }

        const auto path = args[pathArgIndex];
        const auto format = args[formatArgIndex];   // "VST3" or "CLAP", see PluginHost::formatNameForPath.

        PluginHost host;
        const auto result = host.loadPlugin (path, format, 44100.0, 512);

        if (result.instance == nullptr)
        {
            report ("SCAN_PLUGIN FAIL: " + result.error);
            setApplicationReturnValue (1);
            quit();
            return;
        }

        // Optional description XML file, sparing the parent a rescan.
        // Write failure only loses that shortcut.
        const auto descArgIndex = formatArgIndex + 1;
        if (descArgIndex < args.size())
        {
            if (const auto xml = result.description.createXml())
                xml->writeTo (juce::File (args[descArgIndex]));
        }
        else
        {
            // Describe mode lists every plugin the file exports.
            // Each is instantiated, so only vetted ones list.
            // One crash marks the whole file unusable.
            std::vector<juce::PluginDescription> entries { result.description };

            if (PluginIdentifier::parse (path).subId.isEmpty())
            {
                for (const auto& d : host.findAllTypes (path, format))
                {
                    if (PluginIdentifier::same (d.fileOrIdentifier, result.description.fileOrIdentifier))
                        continue;

                    if (host.loadPlugin (d.fileOrIdentifier, format, 44100.0, 512, &d).instance == nullptr)
                    {
                        report ("SCAN_PLUGIN FAIL: could not load " + d.fileOrIdentifier);
                        setApplicationReturnValue (1);
                        quit();
                        return;
                    }

                    entries.push_back (d);
                }
            }

            for (const auto& d : entries)
                report ("SCAN_PLUGIN ENTRY: " + d.fileOrIdentifier + "\t" + d.name + "\t" + d.manufacturerName);
        }

        // Tab-separated name/vendor for scanIsolatedAndDescribe().
        report ("SCAN_PLUGIN PASS: " + result.description.name + "\t" + result.description.manufacturerName);
        setApplicationReturnValue (0);
        quit();
    }

    static void report (const juce::String& line)
    {
        juce::Logger::writeToLog (line);
        std::cout << line << std::endl;
    }

   #if JUCE_DEBUG && JUCE_WINDOWS
    /** Debug CRT dialogs would stall headless agent runs.

        Routes them to stderr and exits non-zero instead.
        Skipped under a debugger. Release never shows them. */
    static void silenceCrtCrashDialogs()
    {
        if (juce::juce_isRunningUnderDebugger())
            return;

        // abort(): no message box or error reporting.
        _set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

        // _CrtDbgReport family: stderr instead of dialogs.
        for (int reportType : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT })
        {
            _CrtSetReportMode (reportType, _CRTDBG_MODE_FILE);
            _CrtSetReportFile (reportType, _CRTDBG_FILE_STDERR);
        }

        // Default handler opens a crash dialog; log instead.
        _set_invalid_parameter_handler ([] (const wchar_t* expr, const wchar_t* func,
                                            const wchar_t* file, unsigned int line, std::uintptr_t)
        {
            juce::Logger::writeToLog ("CRT invalid parameter: "
                + juce::String (func != nullptr ? func : L"?") + " ("
                + juce::String (file != nullptr ? file : L"?") + ":" + juce::String ((int) line) + ") "
                + juce::String (expr != nullptr ? expr : L""));
        });

        // Log a backtrace before terminate's silent abort().
        std::set_terminate ([]
        {
            juce::Logger::writeToLog ("std::terminate called\n" + juce::SystemStats::getStackBacktrace());
            std::abort();
        });

        // No OS hard-error or WER boxes.
        SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    }
   #endif

    class MainWindow final : public juce::DocumentWindow
    {
    public:
        MainWindow (const juce::String& name, std::function<void()> onFrontendReady)
            // No native title bar; App.tsx's Toolbar replaces it.
            // Matching neutral-950 avoids a flash before paint.
            : juce::DocumentWindow (name, juce::Colour (0xff0a0a0a), 0)
        {
            setUsingNativeTitleBar (false);
            setTitleBarHeight (0);   // see constructor comment above.
            auto* content = new MainComponent();
            content->onFrontendReady = std::move (onFrontendReady);
            setContentOwned (content, true);
            setResizable (true, false);
            centreWithSize (1280, 720);
            windowedBounds = getBounds();
            // Off screen until reveal(). A hidden WebView2 loads 3x slower.
            parkOffScreen();
            setVisible (true);
           #if JUCE_WINDOWS
            installSessionEndHook();
           #endif
        }

        void reveal()
        {
            // The page must only ever see its final size.
            // Else maximising shows a half-painted window.
            setCloaked (true);
            holdWebViewBounds (true);
            setBounds (windowedBounds);

            if (restoreFullScreen)
            {
                setFullScreen (true);
                // JUCE bug workaround, see WindowBridge.cpp.
                fixMaximizedWindowBoundsForTaskbar (*this);
            }

            holdWebViewBounds (false);
            setCloaked (false);
            toFront (true);
        }

        // Stays visible: a hidden WebView2 renders the reload 3x slower.
        void hideForProjectSwitch()
        {
            // Cloaked, so the un-maximise is never seen.
            setCloaked (true);
            holdWebViewBounds (true);
            restoreFullScreen = isFullScreen();

            if (restoreFullScreen)
                setFullScreen (false);

            windowedBounds = getBounds();
            parkOffScreen();
            holdWebViewBounds (false);
            setCloaked (false);
        }

        MainComponent* getMainComponent() { return dynamic_cast<MainComponent*> (getContentComponent()); }

        ~MainWindow() override
        {
           #if JUCE_WINDOWS
            removeSessionEndHook();
           #endif
        }

        void requestQuit()
        {
            auto* content = dynamic_cast<MainComponent*> (getContentComponent());
            if (content == nullptr)
            {
                juce::JUCEApplication::quit();
                return;
            }

            content->requestQuit ([this] { releaseShutdownBlock(); juce::JUCEApplication::quit(); },
                                  [this] { releaseShutdownBlock(); });
        }

        void openProjectFile (const juce::File& file, bool coldStart)
        {
            if (auto* content = dynamic_cast<MainComponent*> (getContentComponent()))
                content->openProjectFileFromShell (file, coldStart);
        }

        // Still reachable via Alt+F4 or the taskbar.
        void closeButtonPressed() override
        {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
       #if JUCE_WINDOWS
        // DESIGN NOTE: JUCE ignores WM_ENDSESSION, so wrap
        // the window procedure. Unsaved changes block shutdown
        // and open Save. A forced end writes a recovery copy.
        // The peer is never recreated, so hooking once works.
        static constexpr const wchar_t* hookProperty = L"LoomMainWindow";

        void installSessionEndHook()
        {
            auto* peer = getPeer();
            if (peer == nullptr)
                return;

            hookedWindow = (HWND) peer->getNativeHandle();
            SetPropW (hookedWindow, hookProperty, this);
            previousProc = (WNDPROC) SetWindowLongPtrW (hookedWindow, GWLP_WNDPROC, (LONG_PTR) &sessionEndProc);
        }

        void removeSessionEndHook()
        {
            if (hookedWindow == nullptr)
                return;

            releaseShutdownBlock();
            if (IsWindow (hookedWindow))
            {
                SetWindowLongPtrW (hookedWindow, GWLP_WNDPROC, (LONG_PTR) previousProc);
                RemovePropW (hookedWindow, hookProperty);
            }
            hookedWindow = nullptr;
        }

        bool hasUnsavedChanges()
        {
            // Scripted runs never prompt, so never block.
            if (juce::SystemStats::getEnvironmentVariable ("LOOM_NO_QUIT_PROMPT", {}).isNotEmpty())
                return false;

            auto* content = dynamic_cast<MainComponent*> (getContentComponent());
            return content != nullptr && content->hasUnsavedChanges();
        }

        static LRESULT CALLBACK sessionEndProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto* self = static_cast<MainWindow*> (GetPropW (hwnd, hookProperty));
            if (self == nullptr)
                return DefWindowProcW (hwnd, message, wParam, lParam);

            if (message == WM_QUERYENDSESSION && self->hasUnsavedChanges())
            {
                if (! self->shutdownBlocked)
                {
                    self->shutdownBlocked = ShutdownBlockReasonCreate (hwnd, L"Loom has unsaved changes.") != FALSE;
                    juce::Logger::writeToLog ("Session end requested with unsaved changes, asking to save");
                }
                self->requestQuit();
                return FALSE;
            }

            if (message == WM_ENDSESSION && wParam != FALSE && self->hasUnsavedChanges() && ! self->recoveryWritten)
            {
                self->recoveryWritten = true;
                if (auto* content = dynamic_cast<MainComponent*> (self->getContentComponent()))
                {
                    const auto file = content->saveRecoveryCopy();
                    juce::Logger::writeToLog (file != juce::File{}
                                                  ? "Session ending unanswered, unsaved changes written to " + file.getFullPathName()
                                                  : juce::String ("Session ending unanswered, writing a recovery copy failed"));
                }
                return 0;
            }

            return CallWindowProcW (self->previousProc, hwnd, message, wParam, lParam);
        }

        HWND hookedWindow = nullptr;
        WNDPROC previousProc = nullptr;
        bool shutdownBlocked = false;
        bool recoveryWritten = false;
       #endif

        void releaseShutdownBlock()
        {
           #if JUCE_WINDOWS
            if (shutdownBlocked && hookedWindow != nullptr)
                ShutdownBlockReasonDestroy (hookedWindow);
            shutdownBlocked = false;
           #endif
        }

        juce::Rectangle<int> windowedBounds;
        bool restoreFullScreen = true;

        // Already at the size reveal() will give it.
        void parkOffScreen()
        {
            const auto& displays = juce::Desktop::getInstance().getDisplays();
            auto size = windowedBounds;

            if (restoreFullScreen)
                if (const auto* display = displays.getDisplayForRect (windowedBounds))
                    size = display->userBounds.toNearestInt();

            setBounds (size.withPosition (displays.getTotalBounds (true).getRight() + 100, 0));
        }

        void holdWebViewBounds (bool held)
        {
            if (auto* content = getMainComponent())
                content->holdWebViewBounds (held);
        }

        void setCloaked (bool cloaked)
        {
           #if JUCE_WINDOWS
            if (auto* peer = getPeer())
            {
                const BOOL value = cloaked ? TRUE : FALSE;
                DwmSetWindowAttribute ((HWND) peer->getNativeHandle(), DWMWA_CLOAK, &value, sizeof (value));
            }
           #endif
        }

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
    };

    std::unique_ptr<LoomSplash> splash;
    juce::uint32 splashStartMs = 0;
    bool revealing = false, startupDone = false;
    int splashGeneration = 0;
    std::unique_ptr<MainWindow> mainWindow;
    std::unique_ptr<PluginSandboxWorker> sandboxWorker;   // only set in worker mode.
};

} // namespace loom

START_JUCE_APPLICATION (loom::LoomApplication)
