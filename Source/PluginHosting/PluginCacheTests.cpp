#include "PluginCache.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    // Never touches the real per-machine cache.
    struct TempCacheFile
    {
        juce::File file { juce::File::createTempFile (".xml") };
        ~TempCacheFile() { file.deleteFile(); }
    };
}

/**
    PluginCache load/save round trip.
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

        // Distinct non-zero values catch field mix-ups.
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

        // One file spelled twice, plus two sub-plugins.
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
