// A tiny, real CLAP plugin that crashes on instantiation: the CLAP
// counterpart to TestFixtures/LoomCrashTestPlugin's VST3 fixture, exercising
// the same out-of-process scanning safety net (Source/PluginHosting/
// PluginScanner.h, §2.1/§8 M6) now that ProjectController::loadPlugin routes
// CLAP plugins through it too (M7). See LoomCrashTestPlugin/PluginProcessor.cpp
// for why std::abort() rather than undefined behaviour, and
// PluginScannerTests.cpp for how the isolation guarantee is proven (this
// process staying alive after spawning a real child that crashes for real).
//
// Crashes inside factory->create_plugin(): the CLAP analogue of the VST3
// fixture's AudioProcessor constructor, the point actual instantiation
// happens, reached by PluginHost::loadPlugin() (and so by --scan-plugin)
// but not by a plain descriptor scan (ClapPluginFormat::findAllTypesForFile
// never creates a plugin instance, only reads the factory's descriptors).

#include <clap/clap.h>

#include <cstdlib>
#include <cstring>

namespace
{
    const char* const noFeatures[] = { nullptr };

    const clap_plugin_descriptor_t pluginDescriptor = {
        CLAP_VERSION_INIT,
        "com.loom.clapcrashtestplugin",
        "LoomClapCrashTestPlugin",
        "Loom",
        "", "", "", "0.1.0",
        "Loom's minimal real crash-on-instantiate CLAP fixture",
        noFeatures
    };

    const clap_plugin_t* CLAP_ABI factoryCreatePlugin (const clap_plugin_factory_t*, const clap_host_t*,
                                                        const char*)
    {
        // The entire point of this plugin, see the file comment.
        // std::abort() rather than undefined behaviour: guaranteed, portable,
        // unambiguous abnormal termination.
        std::abort();
    }

    uint32_t CLAP_ABI factoryGetPluginCount (const clap_plugin_factory_t*) { return 1; }

    const clap_plugin_descriptor_t* CLAP_ABI factoryGetPluginDescriptor (const clap_plugin_factory_t*, uint32_t index)
    {
        return index == 0 ? &pluginDescriptor : nullptr;
    }

    const clap_plugin_factory_t pluginFactory = {
        &factoryGetPluginCount, &factoryGetPluginDescriptor, &factoryCreatePlugin
    };

    int entryInitCount = 0;

    bool CLAP_ABI entryInit (const char*) { ++entryInitCount; return true; }
    void CLAP_ABI entryDeinit() { --entryInitCount; }

    const void* CLAP_ABI entryGetFactory (const char* factoryId)
    {
        if (factoryId != nullptr && std::strcmp (factoryId, CLAP_PLUGIN_FACTORY_ID) == 0)
            return &pluginFactory;
        return nullptr;
    }
}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    &entryInit,
    &entryDeinit,
    &entryGetFactory
};
