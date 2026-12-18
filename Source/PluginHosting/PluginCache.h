#pragma once

#include "PluginDirectoryScanner.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

/**
    On-disk cache of the last plugin catalogue.
    Fills the picker at launch, before the sweep finishes.
    The sweep still runs and rewrites it.

    Stored size and mtime feed the sweep's skip-cache.
    Failed scans are kept too, so they are not retried.
*/
class PluginCache
{
public:
    // Real per-machine location: userApplicationDataDirectory/Loom/PluginCache.xml.
    PluginCache();

    explicit PluginCache (juce::File customCacheFile);

    [[nodiscard]] std::vector<AvailablePluginInfo> load() const;
    [[nodiscard]] std::vector<FailedPluginInfo> loadFailed() const;
    void save (const std::vector<AvailablePluginInfo>& plugins, const std::vector<FailedPluginInfo>& failed) const;

private:
    const juce::File file;

    [[nodiscard]] static juce::File defaultCacheFile();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginCache)
};

} // namespace loom
