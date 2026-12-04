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
