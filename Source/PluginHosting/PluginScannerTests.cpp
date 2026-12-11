#include "PluginCache.h"
#include "PluginDirectoryScanner.h"
#include "PluginScanner.h"
#include "PluginHost.h"
#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;
    constexpr int scanTimeoutMs = 10000;

    // JUCE_PLUGIN_ARTEFACT_FILE paths from CMakeLists.txt.
    juce::String goodPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }
    juce::String crashPluginPath() { return LOOM_CRASH_TEST_PLUGIN_VST3_PATH; }

    // CLAP fixtures, set via CMakeLists.txt.
    juce::String goodClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }
    juce::String crashClapPluginPath() { return LOOM_CLAP_CRASH_TEST_PLUGIN_PATH; }
}

/**
    End-to-end scan isolation tests with real subprocesses.

    Broken isolation crashes this whole test binary.
    A "Unit tests: " line without summary means that.
*/
class PluginScannerTests final : public juce::UnitTest
{
public:
    PluginScannerTests() : juce::UnitTest ("PluginScanner", "Loom") {}

    void runTest() override
    {
        beginTest ("scanIsolated passes a well-behaved VST3 plugin");
        runGoodPluginTest (goodPluginPath(), "VST3");

        beginTest ("scanIsolated survives and rejects a VST3 plugin that crashes on load");
        runCrashingPluginTest (crashPluginPath(), "VST3");

        beginTest ("ProjectController::loadPlugin rejects a crashing VST3 plugin before it reaches this process, and stays usable afterward");
        runLoadPluginRejectsCrashTest (crashPluginPath(), goodPluginPath());

        // Isolation must cover CLAP too.
        beginTest ("scanIsolated survives and rejects a CLAP plugin that crashes on load");
        runCrashingPluginTest (crashClapPluginPath(), "CLAP");

        beginTest ("ProjectController::loadPlugin rejects a crashing CLAP plugin before it reaches this process, and stays usable afterward");
        runLoadPluginRejectsCrashTest (crashClapPluginPath(), goodClapPluginPath());

        // Failures stay retryable.
        beginTest ("scanIsolated never memoizes a failed scan");
        runFailedScanNotMemoizedTest (crashClapPluginPath(), "CLAP");

        beginTest ("Folder sweep lists a file reached twice once, and stores its failures");
        runFolderSweepTest();

        beginTest ("PluginCache round-trips failed scans");
        runFailedCacheRoundTripTest();
    }

private:
    void runGoodPluginTest (const juce::String& path, const juce::String& format)
    {
        PluginScanner scanner;
        juce::String error;
        const bool ok = scanner.scanIsolated (path, format, error, scanTimeoutMs);

        expect (ok, "the well-behaved fixture should pass an isolated scan: " + error);
    }

    void runCrashingPluginTest (const juce::String& path, const juce::String& format)
    {
        PluginScanner scanner;
        juce::String error;
        const bool ok = scanner.scanIsolated (path, format, error, scanTimeoutMs);

        expect (! ok, "the crashing fixture must NOT pass an isolated scan");
        expect (error.isNotEmpty(), "a rejection should always come with a reason");

        // Still running proves isolation held.
        logMessage ("survived scanning a crashing " + format + " plugin - isolation held. reason: " + error);
    }

    void runFailedScanNotMemoizedTest (const juce::String& crashPath, const juce::String& format)
    {
        PluginScanner scanner;
        juce::String firstError, secondError;

        expect (! scanner.scanIsolated (crashPath, format, firstError, scanTimeoutMs),
                "the crashing fixture must fail its first scan");
        expect (! scanner.scanIsolated (crashPath, format, secondError, scanTimeoutMs),
                "the crashing fixture must fail again - a failed scan is never trusted from the memo");
    }

    void runFolderSweepTest()
    {
        const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory)
                              .getNonexistentChildFile ("LoomSweepTest", {});
        const auto nested = root.getChildFile ("nested");
        expect (nested.createDirectory().wasOk());
        expect (juce::File (goodClapPluginPath()).copyFileTo (nested.getChildFile ("Good.clap")));
        expect (juce::File (crashClapPluginPath()).copyFileTo (root.getChildFile ("Crash.clap")));

        const auto junction = root.getSiblingFile (root.getFileName() + "Link");
        juce::ChildProcess mklink;
        const bool linked = mklink.start ("cmd /c mklink /J \"" + junction.getFullPathName() + "\" \""
                                          + nested.getFullPathName() + "\"")
                            && mklink.waitForProcessToFinish (5000) && junction.isDirectory();

        juce::StringArray folders { root.getFullPathName(), nested.getFullPathName() };
        if (linked)
            folders.add (junction.getFullPathName());
        else
            logMessage ("could not create a junction; skipping that case");

        PluginDirectoryScanner sweeper;
        sweeper.scanNow (folders, {}, {});
        expectEquals ((int) sweeper.getFound().size(), 1, "the good plugin is listed once");
        expectEquals ((int) sweeper.getFailed().size(), 1, "the crashing plugin is recorded");
        expectEquals (sweeper.getScansLaunched(), 2);

        if (! sweeper.getFailed().empty())
            expect (sweeper.getFailed().front().isSticky(), "a crash is not retried");

        const auto found = sweeper.getFound();
        const auto failed = sweeper.getFailed();

        sweeper.scanNow (folders, found, failed);
        expectEquals (sweeper.getScansLaunched(), 0, "unchanged files need no child");
        expectEquals ((int) sweeper.getFailed().size(), 1, "the failure is carried over");

        sweeper.scanNow (folders, found, failed, true);
        expectEquals (sweeper.getScansLaunched(), 1, "retry rescans the failed file");

        auto timedOut = failed;
        if (! timedOut.empty())
        {
            timedOut.front().rejected = false;
            timedOut.front().timeouts = 1;
        }
        sweeper.scanNow (folders, found, timedOut);
        expectEquals (sweeper.getScansLaunched(), 1, "a first timeout gets one retry");

        if (linked)
            junction.deleteFile();
        root.deleteRecursively();
    }

    void runFailedCacheRoundTripTest()
    {
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory)
                              .getNonexistentChildFile ("LoomPluginCacheTest", ".xml");
        PluginCache cache (file);

        FailedPluginInfo f;
        f.path = "C:\\Plugins\\Bad.clap";
        f.format = "CLAP";
        f.reason = "scanner process exited with code 3";
        f.fileSize = 1234;
        f.modificationTimeMs = 1700000000000;
        f.timeouts = 1;
        cache.save ({ { "C:\\Plugins\\Good.clap", "Good", "Loom", "CLAP", 10, 20 } }, { f });

        const auto loaded = cache.loadFailed();
        expectEquals ((int) loaded.size(), 1);
        if (! loaded.empty())
        {
            expectEquals (loaded.front().path, f.path);
            expectEquals (loaded.front().reason, f.reason);
            expect (loaded.front().modificationTimeMs == f.modificationTimeMs);
            expectEquals (loaded.front().timeouts, 1);
            expect (! loaded.front().rejected && ! loaded.front().isSticky());
        }
        expectEquals ((int) cache.load().size(), 1, "plugins still load beside failures");
        file.deleteFile();
    }

    void runLoadPluginRejectsCrashTest (const juce::String& crashPath, const juce::String& goodPath)
    {
        ProjectController controller;

        const auto crashResult = controller.loadPlugin (crashPath, testSampleRate, testBlockSize, {});
        expect (crashResult.id == invalidNodeId, "a plugin that fails its isolated scan must not become a node");
        expect (crashResult.error.isNotEmpty());
        // 2: the default Output and Mixer nodes.
        expectEquals (controller.getGraphModel().getAllNodes().size(), (size_t) 2,
                      "GraphModel should have nothing but the default Output/Mixer nodes to show for the rejected load");

        // The controller must still work afterward.
        const auto gain = controller.addNode (NodeKind::Gain, {});
        expect (controller.getGraphModel().containsNode (gain),
               "ProjectController must still function normally after rejecting a crashing plugin");

        const auto goodResult = controller.loadPlugin (goodPath, testSampleRate, testBlockSize, {});
        expect (goodResult.id != invalidNodeId, "a well-behaved plugin should still load fine afterward: " + goodResult.error);
    }
};

static PluginScannerTests pluginScannerTests;

} // namespace loom
