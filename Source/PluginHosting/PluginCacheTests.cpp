#include "PluginCache.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    // Same rationale as AppSettingsTests.cpp's TempSettingsFile: never let a
    // test touch the real per-machine cache file, and clean up regardless of
    // how the test returns.
    struct TempCacheFile
    {
        juce::File file { juce::File::createTempFile (".xml") };
        ~TempCacheFile() { file.deleteFile(); }
    };
}

/**
    §8, M10 polish: PluginCache's load/save round trip — the persistence
    that lets the plugin picker show last session's catalogue immediately on
    launch, instead of sitting empty until PluginDirectoryScanner's fresh
    sweep re-finds everything.
*/
class PluginCacheTests final : public juce::UnitTest
{
public:
    PluginCacheTests() : juce::UnitTest ("PluginCache", "Loom") {}

    void runTest() override
    {
        beginTest ("save persists across separate PluginCache instances pointed at the same file");
        runRoundTripTest();

        beginTest ("load drops repeated entries for the same plugin");
        runDuplicateLoadTest();
    }

private:
    void runRoundTripTest()
    {
        TempCacheFile temp;

        // Non-trivial size/modTime values (not 0, and not equal to each
        // other) so a field mix-up in load()/save() would actually be
        // caught rather than accidentally passing via two matching zeros.
        const std::vector<AvailablePluginInfo> plugins {
            { "C:/VST3/Foo.vst3", "Foo", "Acme", "VST3", 123456, 1700000000000LL },
            { "C:/CLAP/Bar.clap", "Bar", "Acme", "CLAP", 654321, 1700000005000LL },
        };

        PluginCache writer (temp.file);
        writer.save (plugins);

        PluginCache reader (temp.file);
        const auto reloaded = reader.load();

        expectEquals (reloaded.size(), plugins.size());
        for (size_t i = 0; i < plugins.size(); ++i)
        {
            expect (reloaded[i].identifier == plugins[i].identifier);
            expect (reloaded[i].name == plugins[i].name);
            expect (reloaded[i].vendor == plugins[i].vendor);
            expect (reloaded[i].format == plugins[i].format);
            expectEquals (reloaded[i].fileSize, plugins[i].fileSize,
                          "fileSize should round-trip through save/load - it's the skip-cache's basis");
            expectEquals (reloaded[i].modificationTimeMs, plugins[i].modificationTimeMs,
                          "modificationTimeMs should round-trip through save/load - it's the skip-cache's basis");
        }
    }

    void runDuplicateLoadTest()
    {
        TempCacheFile temp;

        // Same file spelled two ways, plus two distinct sub-plugins of
        // one .clap that must both survive.
        PluginCache (temp.file).save ({ { "C:\\VST3\\Foo.vst3", "Foo", "Acme", "VST3" },
                                        { "c:/vst3/foo.vst3", "Foo", "Acme", "VST3" },
                                        { "C:\\CLAP\\Multi.clap|a", "A", "Acme", "CLAP" },
                                        { "C:\\CLAP\\Multi.clap|b", "B", "Acme", "CLAP" } });

        const auto reread = PluginCache (temp.file).load();
        expectEquals (reread.size(), (size_t) 3);
    }
};

static PluginCacheTests pluginCacheTests;

} // namespace loom
