#pragma once

#include "PluginScanner.h"
#include "PluginVettingCache.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// One catalogue entry from a folder sweep.
// `identifier` is a path, or "path|clapId".
// It becomes NodeDescriptor::pluginIdentifier unchanged.
//
// Size and mtime are as of the last verified scan.
// VST3 bundles use their inner binary's.
struct AvailablePluginInfo
{
    juce::String identifier;
    juce::String name;
    juce::String vendor;
    juce::String format;   // "VST3" or "CLAP"
    juce::int64 fileSize = 0;
    juce::int64 modificationTimeMs = 0;
};

/**
    Background sweep of user folders for VST3 and CLAP plugins.

    One isolated child per file, sequentially.
    Batching would let one bad plugin kill the rest.

    PluginCache persists results. MainComponent merges them.

    Unchanged files in `knownGood` skip the rescan.
    Only successes are recorded, so failures retry every sweep.
*/
class PluginDirectoryScanner : private juce::Thread
{
public:
    PluginDirectoryScanner();
    ~PluginDirectoryScanner() override;

    // Called on the message thread, incrementally.
    // scanning == false marks finish or cancel.
    using ProgressCallback = std::function<void (bool scanning, const std::vector<AvailablePluginInfo>& foundSoFar)>;
    void setProgressCallback (ProgressCallback cb) { onProgress = std::move (cb); }

    // Cancels and waits for any running sweep first.
    void startScan (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGood = {});

private:
    void run() override;
    void notifyProgress (bool scanning);

    juce::StringArray foldersToScan;
    std::vector<AvailablePluginInfo> knownGood;
    std::vector<AvailablePluginInfo> found;
    ProgressCallback onProgress;
    PluginScanner scanner;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginDirectoryScanner)
};

} // namespace loom
