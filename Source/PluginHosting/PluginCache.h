#pragma once

#include "PluginDirectoryScanner.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

/**
    On-disk cache of the last-known plugin catalogue. Without this, `availablePlugins` starts empty on every
    launch and only fills back in as `PluginDirectoryScanner`'s fresh sweep
    (one isolated child process per file) rediscovers each plugin, which
    means the picker is empty for however long that sweep takes even though
    every plugin in it was already known-good last session.

    `MainComponent` loads this once at construction, before the fresh sweep
    even starts, so `availablePlugins` is populated with last session's
    result immediately; the sweep still always runs (this is a cache, not a
    substitute for re-verifying), and `MainComponent` writes the merged
    result back once each sweep completes — see its progress-callback
    comment for why the merge is additive mid-sweep and only fully
    resynced (dropping anything no longer found) at the end.

    Same per-machine home and load/save shape as `AppSettings`, and the same
    test-only explicit-`juce::File` constructor to avoid a test round-
    tripping through the real developer machine's actual cache.

    Each entry also persists the file size/modification-time it had when
    last actually verified (`AvailablePluginInfo::fileSize`/
    `modificationTimeMs`) — this is what lets `PluginDirectoryScanner`'s
    skip-cache (see its own class comment) survive across launches, not
    just within one running sweep: `load()`'s result is what `MainComponent`
    hands to `startScan()` as `knownGood`.
*/
class PluginCache
{
public:
    // Real per-machine location: userApplicationDataDirectory/Loom/PluginCache.xml.
    PluginCache();

    explicit PluginCache (juce::File customCacheFile);

    [[nodiscard]] std::vector<AvailablePluginInfo> load() const;
    void save (const std::vector<AvailablePluginInfo>& plugins) const;

private:
    const juce::File file;

    [[nodiscard]] static juce::File defaultCacheFile();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginCache)
};

} // namespace loom
