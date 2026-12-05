// CLAP fixture that crashes, to test scan isolation.
//
// Crashes in create_plugin(), so descriptor scans survive.
// Instantiation, including --scan-plugin, does not.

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
        // abort(), not UB: guaranteed abnormal termination.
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
