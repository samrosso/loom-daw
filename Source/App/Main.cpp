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

// silenceCrtCrashDialogs() below reaches for the debug CRT report knobs and
// SetErrorMode directly; no JUCE wrapper exists for either. NOMINMAX /
// WIN32_LEAN_AND_MEAN first, same reason WindowBridge.cpp's windows.h
// include needs them.
// The session-end hook (MainWindow's sessionEndProc) needs windows.h in
// every build.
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
    const juce::String getApplicationVersion() override { return "0.1.0"; }

    // M6, §2.1/§8: PluginScanner launches --scan-plugin while the main
    // instance is already running. The default single-instance lock
    // (moreThanOneInstanceAllowed() == false everywhere else) would
    // otherwise forward this launch's command line to that instance via
    // anotherInstanceStarted() and exit immediately, defeating the point of
    // an isolated scan process. Checked via getCommandLineParameterArray()
    // rather than the commandLine argument initialise() receives, since JUCE
    // decides this before initialise() is called
    // (juce_ApplicationBase.cpp's initialiseApp() checks it ahead of
    // computing that argument).
    // M9, §5.3/§8: juce::ChildProcessCoordinator::launchWorkerProcess passes
    // its worker a single "--<uniqueId>:<pipeName>" token (see
    // PluginSandboxProtocol.h's commandLineUniqueID and
    // juce_ConnectedChildProcess.cpp's getCommandLinePrefix), not a fixed
    // flag like --scan-plugin's, so startsWith recognizes it, not
    // contains/exact-match.
    // Headless runs (--run-tests[=...], --audio-selftest, --bench-*) never
    // forward either: forwarded, they exited 0 having run nothing, so a
    // test run beside an open Loom GUI reported a false pass.
    // LOOM_ALLOW_SECOND_INSTANCE lets scripts/launch.ps1 and screenshot.ps1
    // run an agent's own GUI next to the user's (scripts/lib/LoomRun.ps1).
    bool moreThanOneInstanceAllowed() override
    {
        if (juce::SystemStats::getEnvironmentVariable ("LOOM_ALLOW_SECOND_INSTANCE", {}).isNotEmpty())
            return true;

        const auto args = getCommandLineParameterArray();
        if (args.contains ("--scan-plugin"))
            return true;

        for (const auto& arg : args)
            if (arg.startsWith ("--" + sandbox::commandLineUniqueID + ":")
                || arg.startsWith ("--run-tests") || arg == "--audio-selftest" || arg.startsWith ("--bench-"))
                return true;

        return false;
    }

    void initialise (const juce::String& commandLine) override
    {
        // §2.3: plugins misbehave often enough that after-the-fact logs
        // matter more here than in typical app code. One file target, set up
        // first so everything below is captured. Read straight from disk
        // rather than waiting for MainComponent's long-lived AppSettings
        // member, since this decision has to happen before MainWindow/
        // MainComponent exist. AppSettings is cheap to construct and has no
        // shared state to race.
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

        // Offline per-kind node cost benchmark (Source/Nodes/NodeBenchTests.cpp).
        // Runs only the "LoomBench" category; --run-tests skips that test
        // entirely, so it never costs the ordinary suite anything.
        if (commandLine.contains ("--bench-nodes") || commandLine.contains ("--bench-subblock"))
        {
            juce::UnitTestRunner runner;
            runner.setAssertOnFailure (false);
            runner.runTestsInCategory ("LoomBench");
            quit();
            return;
        }

        if (commandLine.contains ("--scan-plugin"))
        {
            runScanPlugin();
            return;
        }

        if (commandLine.contains ("--" + sandbox::commandLineUniqueID + ":"))
        {
            // Deliberately does not return via quit() the way every branch
            // above does (see runPluginSandboxWorker's comment). This
            // process stays alive, servicing PluginSandboxWorker's control/
            // audio channels, until its coordinator disconnects.
            runPluginSandboxWorker (commandLine, sandboxWorker);
            return;
        }

        // Only the GUI needs WebView2; every headless mode above returned
        // already. Must run before MainComponent creates the browser.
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

        // Double-click on a .loomproj (FileAssociation.h): Explorer launched
        // us as Loom.exe "<path>".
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

    // A second launch while this instance is running (the single-instance
    // lock above forwards its command line here and exits). A double-clicked
    // project opens in this window instead of a second Loom fighting over
    // the audio device.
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

    // Every quit request goes through the unsaved-changes prompt, see
    // MainComponent::requestQuit. The window's close, the toolbar's close
    // and a Windows shutdown all arrive here.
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
    /** Headless test entry point, driven by scripts/test.ps1.

        Sets a non-zero exit code on failure so CI and the script can tell
        "ran clean" from "ran and failed". juce::UnitTestRunner reports
        failures only in its results, not via the process exit code.
    */
    void runUnitTests()
    {
        juce::UnitTestRunner runner;
        runner.setAssertOnFailure (false);

        // --render-threads=N renders every graph the suite builds through N
        // threads, forced parallel, so the whole suite can run at Auto too.
        const auto threadsArg = getCommandLineParameters().fromFirstOccurrenceOf ("--render-threads=", false, false)
                                    .upToFirstOccurrenceOf (" ", false, false);
        if (threadsArg.isNotEmpty())
        {
            const int threads = threadsArg == "auto" ? AppSettings::resolveAudioThreadCount (0) : threadsArg.getIntValue();
            render::ParallelGraphRenderer::setTestDefaults (threads, true);
            std::cout << "Rendering with " << threads << " threads, forced parallel" << std::endl;
        }

        // --run-tests=Name1,Name2 runs only the named test classes, for
        // fast iteration on one suite. Plain --run-tests runs them all.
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

                // loom.log only exists while Settings' debug logging is
                // on, so failures are echoed to stdout as well.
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
        Live-device counterpart to the offline render test
        (Source/Nodes/NodeProcessorTests.cpp), driven by scripts/audio-selftest.ps1.

        The offline test proves the DSP is numerically correct with no real
        device involved (§2.3's correctness gate); it never touches
        AudioDeviceManager. This proves the other half: that LoomAudioEngine
        + AudioDeviceManager actually open a real device and keep the
        callback running, the one thing manual listening would normally be
        for and the one thing this repo has no other automated coverage of.

        Builds a standalone Sine -> Gain -> Output graph directly, the same
        shape the offline test uses, rather than through
        ProjectController/GraphModel, since SineSourceProcessor is
        deliberately not a NodeKind the bridge can construct (see
        SineSourceProcessor.h).
    */
    void runAudioSelfTest()
    {
        // Through the Loom renderer at this machine's Audio threads setting,
        // so the selftest covers the render path the app really uses.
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

        TransportState transport;   // M10: this standalone graph has no GraphModel to own one
        ModulationRouter router;    // ditto; unused here, no Control edges in this fixed graph
        SamplePreviewPlayer previewPlayer;   // ditto; nothing to preview in this fixed graph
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

        // Let it actually run rather than just open: proves the callback
        // keeps firing cleanly, not merely that the device negotiated.
        juce::Thread::sleep (2000);

        deviceManager.removeAudioCallback (&engine);
        deviceManager.closeAudioDevice();

        setApplicationReturnValue (0);
        quit();
    }

    /**
        M6, §2.1/§8: the isolated-scan child PluginScanner launches. Scans
        and instantiates exactly one plugin, in this disposable process,
        then exits with 0 (safe to load in the main process) or 1 (a
        graceful failure: not found, not a valid plugin, etc.). If the
        plugin crashes, this process dies with a non-zero/abnormal exit
        code, which is the signal PluginScanner watches for. Nothing to
        catch here: that's the point of a disposable child instead of a
        try/catch in the main process.

        No GUI, no audio device, no ProjectController: this exists purely to
        answer "does this plugin crash on load", so it needs only the
        machinery that question requires.
    */
    void runScanPlugin()
    {
        const auto args = getCommandLineParameterArray();   // ["--scan-plugin", "<path>", "<format>", "<descFile>"?]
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
        const auto format = args[formatArgIndex];   // "VST3" or "CLAP" - see PluginHost::formatNameForPath

        PluginHost host;
        const auto result = host.loadPlugin (path, format, 44100.0, 512);

        if (result.instance == nullptr)
        {
            report ("SCAN_PLUGIN FAIL: " + result.error);
            setApplicationReturnValue (1);
            quit();
            return;
        }

        // Optional 4th argument: a file to write the found description to,
        // as XML, so the parent's in-process load can skip repeating
        // findAllTypesForFile() on its message thread. See
        // PluginScanner.h's DESIGN NOTE. A write failure only costs the
        // parent that shortcut, so it doesn't fail the scan.
        const auto descArgIndex = formatArgIndex + 1;
        if (descArgIndex < args.size())
        {
            if (const auto xml = result.description.createXml())
                xml->writeTo (juce::File (args[descArgIndex]));
        }
        else
        {
            // Describe mode (folder scanning): one ENTRY line per plugin the
            // file exports, so a multi-plugin .clap lists each one under its
            // own "path|clapId" identifier (PluginIdentifier.h). Every extra
            // plugin is instantiated too: the catalogue must only list what
            // was vetted, and if one of them crashes this whole child dies,
            // so the file is marked unusable, same as a single bad plugin.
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

        // Tab-separated name/vendor, read back by PluginScanner::
        // scanIsolatedAndDescribe() for background folder scanning (§8, M10
        // polish). scanIsolated()'s existing callers don't capture stdout,
        // so this is purely additive for them.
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
    /** Headless agent runs (scripts/*.ps1, --run-tests, plugin-scan/sandbox
        children) can't dismiss a modal dialog. In a debug build the MSVC CRT
        opens one for every abort() / failed C assert() / invalid-parameter /
        pure-virtual call, the "Debug Error! abort() has been called"
        Abort/Retry/Ignore box, which stalls the run until a human clicks it,
        often several times per run since each crashing child gets its own.

        This routes all of it to stderr instead, so the diagnostic text still
        reaches the agent's console and loom.log, then lets the process die
        with its usual non-zero exit code. Skipped when a debugger is
        attached, so an interactive debug session still breaks on the real
        fault. Release builds never showed these dialogs, hence JUCE_DEBUG. */
    static void silenceCrtCrashDialogs()
    {
        if (juce::juce_isRunningUnderDebugger())
            return;

        // abort(): no message box, no Windows Error Reporting — just exit(3).
        _set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

        // _CrtDbgReport family (C assert(), _RPT*, debug-heap checks): write
        // the message to stderr and return, instead of opening a dialog.
        for (int reportType : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT })
        {
            _CrtSetReportMode (reportType, _CRTDBG_MODE_FILE);
            _CrtSetReportFile (reportType, _CRTDBG_FILE_STDERR);
        }

        // The debug invalid-parameter handler still calls _invoke_watson (a
        // crash dialog) after reporting — replace it with a plain log line.
        _set_invalid_parameter_handler ([] (const wchar_t* expr, const wchar_t* func,
                                            const wchar_t* file, unsigned int line, std::uintptr_t)
        {
            juce::Logger::writeToLog ("CRT invalid parameter: "
                + juce::String (func != nullptr ? func : L"?") + " ("
                + juce::String (file != nullptr ? file : L"?") + ":" + juce::String ((int) line) + ") "
                + juce::String (expr != nullptr ? expr : L""));
        });

        // Uncaught exception / noexcept violation: leave a backtrace behind
        // before the (now silent) abort() that std::terminate performs.
        std::set_terminate ([]
        {
            juce::Logger::writeToLog ("std::terminate called\n" + juce::SystemStats::getStackBacktrace());
            std::abort();
        });

        // OS level: no hard-error / GPF / WER boxes for an outright crash.
        SetErrorMode (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    }
   #endif

    class MainWindow final : public juce::DocumentWindow
    {
    public:
        MainWindow (const juce::String& name, std::function<void()> onFrontendReady)
            // No title bar buttons (0): the window has no native title bar
            // at all (see below). The frontend's header is the only title
            // bar, drawn in ui/src/App.tsx's Toolbar. Background colour is
            // the same neutral-950 that header uses, so there's no colour
            // flash before the WebView's first paint.
            : juce::DocumentWindow (name, juce::Colour (0xff0a0a0a), 0)
        {
            setUsingNativeTitleBar (false);
            setTitleBarHeight (0);   // see constructor comment above
            auto* content = new MainComponent();
            content->onFrontendReady = std::move (onFrontendReady);
            setContentOwned (content, true);
            setResizable (true, false);
            centreWithSize (1280, 720);
            windowedBounds = getBounds();
            // Off screen until reveal(). A hidden WebView2 loads 3x slower.
            moveOffScreen();
            setVisible (true);
           #if JUCE_WINDOWS
            installSessionEndHook();
           #endif
        }

        void reveal()
        {
            setBounds (windowedBounds);

            if (restoreFullScreen)
            {
                setFullScreen (true);
                // Works around a JUCE bug that leaves a borderless maximised
                // window covering the Windows taskbar. See this function's
                // comment in Bridge/WindowBridge.cpp for the mechanism.
                fixMaximizedWindowBoundsForTaskbar (*this);
            }

            toFront (true);
        }

        // Stays visible: a hidden WebView2 renders the reload 3x slower.
        void hideForProjectSwitch()
        {
            // Cloaked, so the un-maximise is never seen.
            setCloaked (true);
            restoreFullScreen = isFullScreen();

            if (restoreFullScreen)
                setFullScreen (false);

            windowedBounds = getBounds();
            moveOffScreen();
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

        // Still reachable via Alt+F4/the taskbar even with no visible close
        // button: DocumentWindow::userTriedToCloseWindow() routes here
        // whether or not setTitleBarButtonsRequired ever created one.
        void closeButtonPressed() override
        {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
       #if JUCE_WINDOWS
        // DESIGN NOTE, Windows shutdown and logoff. JUCE answers
        // WM_QUERYENDSESSION by calling systemRequestedQuit() and returns
        // TRUE only if that quit at once, and ignores WM_ENDSESSION. So the
        // main window's procedure is wrapped. With unsaved changes,
        // WM_QUERYENDSESSION returns FALSE at once, names the reason on
        // Windows' "apps are preventing shutdown" screen and opens the Save
        // prompt, which waits for the user on the desktop. Windows only
        // waits a few seconds and lets the user shut down anyway; that, or
        // a forced shutdown, arrives as WM_ENDSESSION with wParam TRUE, and
        // then the project is written to a recovery copy before the process
        // is ended. The peer is created once, before this runs, and never
        // recreated: nothing in Loom changes the window style afterwards.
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
            // A scripted run never prompts (MainComponent::requestQuit), so
            // it never blocks a session end either.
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

        void moveOffScreen()
        {
            setTopLeftPosition (juce::Desktop::getInstance().getDisplays().getTotalBounds (true).getRight() + 100, 0);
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
    std::unique_ptr<PluginSandboxWorker> sandboxWorker;   // M9, §5.3/§8: only ever set in worker mode
};

} // namespace loom

START_JUCE_APPLICATION (loom::LoomApplication)
