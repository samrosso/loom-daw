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

    // Set by CMakeLists.txt via JUCE_PLUGIN_ARTEFACT_FILE on each fixture's
    // VST3 target — see the comments there and in PluginHostingTests.cpp.
    juce::String goodPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }
    juce::String crashPluginPath() { return LOOM_CRASH_TEST_PLUGIN_VST3_PATH; }

    // M7: the CLAP counterparts, set by CMakeLists.txt via OUTPUT_NAME/SUFFIX
    // on each fixture's plain shared-library target (no JUCE_PLUGIN_ARTEFACT_FILE
    // available - these aren't juce_add_plugin() targets, see their own
    // CMakeLists.txt comments).
    juce::String goodClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }
    juce::String crashClapPluginPath() { return LOOM_CLAP_CRASH_TEST_PLUGIN_PATH; }
}

/**
    Offline coverage of M6's out-of-process scanning safety net (§2.1/§8) —
    real subprocess launches against the real fixtures (TestFixtures/
    LoomTestPlugin, TestFixtures/LoomCrashTestPlugin), not a mock of
    juce::ChildProcess. This is deliberately end to end: the thing actually
    being proven is that a crash inside the scanned plugin does NOT take
    this test process down with it — if PluginScanner's isolation were
    broken (e.g. moreThanOneInstanceAllowed() not letting the --scan-plugin
    child run independently, or the crash somehow happening in-process
    instead), the failure mode wouldn't be a clean red assertion, it would
    be this entire test binary crashing. A visible, dramatic failure is
    still the correct outcome for a broken isolation guarantee - just noting
    it here so a sudden "Unit tests: " line with no summary isn't a mystery.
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

        // M7, §7: the same isolation mechanism, unmodified, now also covers
        // CLAP - scanIsolated() and runScanPlugin() are both parametrized by
        // format string rather than branching on it, so there's no separate
        // "CLAP path" to have gotten wrong; these three tests exist to prove
        // that by construction claim empirically rather than by code reading
        // alone, the same discipline M6's own class comment argues for.
        beginTest ("scanIsolated survives and rejects a CLAP plugin that crashes on load");
        runCrashingPluginTest (crashClapPluginPath(), "CLAP");

        beginTest ("ProjectController::loadPlugin rejects a crashing CLAP plugin before it reaches this process, and stays usable afterward");
        runLoadPluginRejectsCrashTest (crashClapPluginPath(), goodClapPluginPath());

        // Perf: reopening a project / undo / redo / duplicate re-scanned every
        // in-process plugin instance through a fresh isolated child every
        // time (~0.8s each). A path this same PluginScanner has already
        // passed once is trusted for the rest of the session.
        beginTest ("scanIsolated never memoizes a failed scan");
        runFailedScanNotMemoizedTest (crashClapPluginPath(), "CLAP");

        // Plugin-load UI freeze: the in-process load used to repeat the
        // child's findAllTypesForFile() on the message thread. The child now
        // hands its description back, and PluginHost uses it as is.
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

        // We're still executing this line at all - in the same process, with
        // the rest of the unit test suite still to come - is itself part of
        // what this test is checking. See the class comment.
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

    void runLoadPluginRejectsCrashTest (const juce::String& crashPath, const juce::String& goodPath)
    {
        ProjectController controller;

        const auto crashResult = controller.loadPlugin (crashPath, testSampleRate, testBlockSize, {});
        expect (crashResult.id == invalidNodeId, "a plugin that fails its isolated scan must not become a node");
        expect (crashResult.error.isNotEmpty());
        // 2, not 0: ProjectController's constructor already adds a default
        // Output node and a default Mixer node (see its own comment) - the
        // rejected plugin load must add nothing on top of that, not leave
        // the graph completely empty.
        expectEquals (controller.getGraphModel().getAllNodes().size(), (size_t) 2,
                      "GraphModel should have nothing but the default Output/Mixer nodes to show for the rejected load");

        // The actual point of isolating the scan: the app - and this
        // specific controller - must still work normally afterward.
        const auto gain = controller.addNode (NodeKind::Gain, {});
        expect (controller.getGraphModel().containsNode (gain),
               "ProjectController must still function normally after rejecting a crashing plugin");

        const auto goodResult = controller.loadPlugin (goodPath, testSampleRate, testBlockSize, {});
        expect (goodResult.id != invalidNodeId, "a well-behaved plugin should still load fine afterward: " + goodResult.error);
    }
};

static PluginScannerTests pluginScannerTests;

} // namespace loom
