#include "PluginDirectoryScanner.h"
#include "PluginIdentifier.h"

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <optional>

namespace loom
{

namespace
{
    // Same fixtures PluginScannerTests.cpp already uses. Rather than staging
    // a fresh folder and copying bundles into it, this points the scanner
    // straight at each fixture's own build-output directory (one folder per
    // fixture) — findChildFiles()'s wildcard only ever picks up the *.vst3/
    // *.clap entries actually in there, so a real crash-vs-well-behaved
    // mixed sweep doesn't need any file staging to prove the point.
    juce::String goodPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }
    juce::String crashPluginPath() { return LOOM_CRASH_TEST_PLUGIN_VST3_PATH; }
    juce::String goodClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // Same "pump the message loop until an async result lands" discipline
    // PluginSandboxTests.cpp already established for a different kind of
    // asynchrony (§2.3: manual listening isn't a CI-safe correctness test).
    bool waitUntil (const std::function<bool()>& predicate, int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<uint32_t> (timeoutMs);
        while (juce::Time::getMillisecondCounter() < deadline)
        {
            if (predicate())
                return true;
            juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
        }
        return predicate();
    }

    // Same TempProjectFile/TempSettingsFile precedent as elsewhere in this
    // test suite — deletes on scope exit regardless of how the test returns.
    struct TempEmptyDirectory
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomEmptyScanTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempEmptyDirectory() { dir.createDirectory(); }
        ~TempEmptyDirectory() { dir.deleteRecursively(); }
    };
}

/**
    §8, M10 polish: PluginDirectoryScanner's background sweep — the actual
    point being proven is the same one M6's PluginScannerTests.cpp proves for
    a single file, extended to a multi-file sweep: a crashing plugin
    encountered partway through must not stop the rest of the sweep or take
    this test process down with it (each file still goes through its own
    isolated child process — see scanIsolatedAndDescribe()).
*/
class PluginDirectoryScannerTests final : public juce::UnitTest
{
public:
    PluginDirectoryScannerTests() : juce::UnitTest ("PluginDirectoryScanner", "Loom") {}

    void runTest() override
    {
        beginTest ("a sweep across folders containing a well-behaved and a crashing plugin finds only the "
                   "well-behaved ones, and still completes");
        runMixedFolderSweepTest();

        beginTest ("a skip-cache entry matching a candidate's current size+mtime is trusted without a fresh "
                   "isolated re-scan");
        runSkipCacheTrustedTest();

        beginTest ("a skip-cache entry whose size/mtime no longer matches is ignored and the file is "
                   "properly re-scanned");
        runSkipCacheStaleTest();

        beginTest ("overlapping folders list each plugin once");
        runOverlappingFoldersTest();
    }

private:
    void runMixedFolderSweepTest()
    {
        PluginDirectoryScanner scanner;

        std::vector<AvailablePluginInfo> lastSnapshot;
        bool sweepFinished = false;

        scanner.setProgressCallback ([&] (bool scanning, const std::vector<AvailablePluginInfo>& found)
        {
            lastSnapshot = found;
            if (! scanning)
                sweepFinished = true;
        });

        const juce::StringArray folders {
            juce::File (goodPluginPath()).getParentDirectory().getFullPathName(),
            juce::File (crashPluginPath()).getParentDirectory().getFullPathName(),
            juce::File (goodClapPluginPath()).getParentDirectory().getFullPathName(),
        };

        scanner.startScan (folders);

        const bool finished = waitUntil ([&] { return sweepFinished; }, 30000);
        expect (finished, "the sweep should complete well within 30s even with a crashing plugin in the mix");
        if (! finished)
            return;

        const bool foundGoodVst3 = std::any_of (lastSnapshot.begin(), lastSnapshot.end(),
            [] (const AvailablePluginInfo& p) { return p.name == "LoomTestPlugin"; });
        expect (foundGoodVst3, "the well-behaved VST3 fixture should be in the catalogue");

        const bool foundGoodClap = std::any_of (lastSnapshot.begin(), lastSnapshot.end(),
            [] (const AvailablePluginInfo& p) { return p.format == "CLAP"; });
        expect (foundGoodClap, "the well-behaved CLAP fixture should be in the catalogue too");

        const bool foundCrasher = std::any_of (lastSnapshot.begin(), lastSnapshot.end(),
            [] (const AvailablePluginInfo& p) { return p.identifier.contains ("Crash"); });
        expect (! foundCrasher, "the crashing fixture must never make it into the catalogue");

        const bool foundBundleInternals = std::any_of (lastSnapshot.begin(), lastSnapshot.end(),
            [] (const AvailablePluginInfo& p) { return p.identifier.containsIgnoreCase (".vst3\\Contents\\")
                                                        || p.identifier.containsIgnoreCase (".vst3/Contents/"); });
        expect (! foundBundleInternals, "a bundle's inner binary is the same plugin, so it must not be listed again");

        // The point of this whole test: still running, in the same process,
        // with the rest of the suite still to come.
        logMessage ("sweep survived a crashing plugin mid-folder - isolation held");
    }

    // The crashing fixture is exactly the right tool to prove the skip-cache
    // path actually skips the real scan, not just that it produces the same
    // result either way: a real isolated re-scan of this file always fails
    // it (see runMixedFolderSweepTest), so if a knownGood entry describing it
    // as already-verified survives into the sweep's result, that can only
    // have happened via the skip-cache short-circuit, never via an actual
    // re-scan.
    void runSkipCacheTrustedTest()
    {
        const juce::File crasher (crashPluginPath());

        PluginDirectoryScanner scanner;
        std::vector<AvailablePluginInfo> lastSnapshot;
        bool sweepFinished = false;

        scanner.setProgressCallback ([&] (bool scanning, const std::vector<AvailablePluginInfo>& found)
        {
            lastSnapshot = found;
            if (! scanning)
                sweepFinished = true;
        });

        const auto fp = fingerprintPluginFile (crasher);
        const std::vector<AvailablePluginInfo> knownGood {
            { crasher.getFullPathName(), "FakeCrasher", "Test", "VST3", fp.size, fp.modTimeMs },
        };

        scanner.startScan ({ crasher.getParentDirectory().getFullPathName() }, knownGood);

        const bool finished = waitUntil ([&] { return sweepFinished; }, 30000);
        expect (finished, "the sweep should still complete");
        if (! finished)
            return;

        const auto trusted = std::find_if (lastSnapshot.begin(), lastSnapshot.end(), [&] (const AvailablePluginInfo& p)
        {
            return p.identifier == crasher.getFullPathName();
        });

        expect (trusted != lastSnapshot.end(), "an unchanged file matching a knownGood entry should be trusted");
        if (trusted != lastSnapshot.end())
            expectEquals (trusted->name, juce::String ("FakeCrasher"),
                          "the trusted entry's name should come from the skip-cache, not a real (impossible) re-scan");
    }

    void runSkipCacheStaleTest()
    {
        const juce::File crasher (crashPluginPath());

        PluginDirectoryScanner scanner;
        std::vector<AvailablePluginInfo> lastSnapshot;
        bool sweepFinished = false;

        scanner.setProgressCallback ([&] (bool scanning, const std::vector<AvailablePluginInfo>& found)
        {
            lastSnapshot = found;
            if (! scanning)
                sweepFinished = true;
        });

        // Same identifier as a "known good" entry, but the recorded size no
        // longer matches the real file — the skip-cache must not trust this,
        // so the sweep has to fall back to a real isolated scan, which
        // correctly rejects the crashing fixture.
        const auto fp = fingerprintPluginFile (crasher);
        const std::vector<AvailablePluginInfo> staleKnownGood {
            { crasher.getFullPathName(), "FakeCrasher", "Test", "VST3", fp.size + 1, fp.modTimeMs },
        };

        scanner.startScan ({ crasher.getParentDirectory().getFullPathName() }, staleKnownGood);

        const bool finished = waitUntil ([&] { return sweepFinished; }, 30000);
        expect (finished, "the sweep should still complete");
        if (! finished)
            return;

        const bool foundCrasher = std::any_of (lastSnapshot.begin(), lastSnapshot.end(), [&] (const AvailablePluginInfo& p)
        {
            return p.identifier == crasher.getFullPathName();
        });

        expect (! foundCrasher, "a stale skip-cache entry must not suppress the real (and correctly failing) re-scan");
    }

    // Runs a sweep and returns the final catalogue, or nothing on timeout.
    std::optional<std::vector<AvailablePluginInfo>> sweep (const juce::StringArray& folders,
                                                           const std::vector<AvailablePluginInfo>& knownGood = {})
    {
        PluginDirectoryScanner scanner;
        std::vector<AvailablePluginInfo> lastSnapshot;
        bool sweepFinished = false;

        scanner.setProgressCallback ([&] (bool scanning, const std::vector<AvailablePluginInfo>& found)
        {
            lastSnapshot = found;
            if (! scanning)
                sweepFinished = true;
        });

        scanner.startScan (folders, knownGood);

        if (! waitUntil ([&] { return sweepFinished; }, 30000))
            return std::nullopt;
        return lastSnapshot;
    }

    void runOverlappingFoldersTest()
    {
        const juce::File good (goodPluginPath());
        const auto folder = good.getParentDirectory();

        // The same folder three times: as-is, upper-cased, and via its
        // parent, which also reaches it recursively.
        const auto result = sweep ({ folder.getFullPathName(),
                                     folder.getFullPathName().toUpperCase(),
                                     folder.getParentDirectory().getFullPathName() });
        expect (result.has_value(), "the sweep should complete");
        if (! result)
            return;

        const auto hits = std::count_if (result->begin(), result->end(), [&] (const AvailablePluginInfo& p)
        {
            return PluginIdentifier::same (p.identifier, good.getFullPathName());
        });
        expectEquals ((int) hits, 1, "a file reachable through several folders must be listed once");
    }
};

static PluginDirectoryScannerTests pluginDirectoryScannerTests;

} // namespace loom
