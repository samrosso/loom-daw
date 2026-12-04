#include "PluginVettingCache.h"
#include "PluginScanner.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    juce::String goodPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }
    juce::String crashPluginPath() { return LOOM_CRASH_TEST_PLUGIN_VST3_PATH; }

    // Never the real per-machine store. Cleans up the store and its session
    // marker however the test returns.
    struct TempStore
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomVettingTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };
        juce::File file { dir.getChildFile ("PluginVetting.xml") };

        TempStore() { dir.createDirectory(); }
        ~TempStore() { dir.deleteRecursively(); }
    };
}

/**
    PluginVettingCache: isolated-scan passes that survive a restart, so a
    project's plugins aren't re-vetted by a child process on every launch.
    The crashing fixture proves a trusted entry really skips the child: a
    real scan of it always fails.
*/
class PluginVettingCacheTests final : public juce::UnitTest
{
public:
    PluginVettingCacheTests() : juce::UnitTest ("PluginVettingCache", "Loom") {}

    void runTest() override
    {
        beginTest ("a recorded pass survives into a new instance after a clean exit");
        runRoundTripTest();

        beginTest ("a session marker left by an unclean exit discards every recorded pass");
        runUncleanExitTest();

        beginTest ("scanIsolated re-scans a changed file and forgets the entry when that scan fails");
        runScannerStaleEntryTest();
    }

private:
    void runRoundTripTest()
    {
        TempStore temp;
        const auto path = goodPluginPath();

        juce::PluginDescription desc;
        desc.name = "RoundTrip";
        desc.manufacturerName = "Acme";
        desc.pluginFormatName = "VST3";
        desc.fileOrIdentifier = path;
        desc.uniqueId = 1234;

        {
            PluginVettingCache writer (temp.file);
            writer.recordPass ("VST3", path, desc);
        }

        PluginVettingCache reader (temp.file);
        expect (! reader.discardedAfterUncleanExit());

        const auto hit = reader.lookup ("VST3", path);
        expect (hit.has_value(), "the pass should load back from disk");
        expect (hit && hit->has_value(), "the description should load back too");
        if (hit && hit->has_value())
        {
            expectEquals ((*hit)->name, juce::String ("RoundTrip"));
            expectEquals ((*hit)->uniqueId, 1234);
        }

        expect (! reader.lookup ("CLAP", path).has_value(), "the format is part of the key");
    }

    void runUncleanExitTest()
    {
        TempStore temp;
        const auto path = goodPluginPath();

        {
            PluginVettingCache first (temp.file);
            first.recordPass ("VST3", path, std::nullopt);
        }

        // Simulate a crash: the marker a live instance holds is still there.
        temp.file.getSiblingFile ("PluginVetting.session").replaceWithText ("1");

        PluginVettingCache afterCrash (temp.file);
        expect (afterCrash.discardedAfterUncleanExit());
        expect (! afterCrash.lookup ("VST3", path).has_value(),
                "nothing from before a crash may be trusted without a fresh child scan");
    }

    void runScannerStaleEntryTest()
    {
        TempStore temp;
        const auto crasher = crashPluginPath();

        {
            PluginVettingCache earlierLaunch (temp.file);
            earlierLaunch.recordPass ("VST3", crasher, std::nullopt);
        }

        // Rewrite the recorded fingerprint so it no longer matches the file.
        auto xml = juce::parseXML (temp.file);
        expect (xml != nullptr);
        if (xml == nullptr)
            return;
        for (auto* e : xml->getChildIterator())
            e->setAttribute ("size", juce::String (e->getStringAttribute ("size").getLargeIntValue() + 1));
        xml->writeTo (temp.file);

        auto cache = std::make_shared<PluginVettingCache> (temp.file);
        PluginScanner scanner;
        scanner.setPersistentVetting (cache);

        juce::String error;
        expect (! scanner.scanIsolated (crasher, "VST3", error), "a changed file must get a real (failing) scan");

        // Exit cleanly, then reopen: the failed entry must be gone from disk.
        scanner.setPersistentVetting (nullptr);
        cache.reset();
        PluginVettingCache reopened (temp.file);
        expect (! reopened.lookup ("VST3", crasher).has_value());
        expect (temp.file.loadFileAsString().indexOf ("VETTED") < 0, "the failed file's entry should be erased");
    }
};

static PluginVettingCacheTests pluginVettingCacheTests;

} // namespace loom
