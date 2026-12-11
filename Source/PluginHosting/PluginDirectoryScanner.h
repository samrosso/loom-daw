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

// A file whose isolated scan failed, as of that scan.
// Size and mtime as in AvailablePluginInfo.
struct FailedPluginInfo
{
    juce::String path;
    juce::String format;
    juce::String reason;
    juce::int64 fileSize = 0;
    juce::int64 modificationTimeMs = 0;
    int timeouts = 0;
    bool rejected = false;

    // A timeout may mean a slow machine. One retry.
    [[nodiscard]] bool isSticky() const noexcept { return rejected || timeouts >= 2; }
};

/**
    Background sweep of user folders for VST3 and CLAP plugins.

    One isolated child per file, sequentially.
    Batching would let one bad plugin kill the rest.

    PluginCache persists results. MainComponent merges them.

    Unchanged files in `knownGood` skip the rescan.
    Unchanged sticky `knownFailed` files skip it too.
    retryFailed overrides that.
*/
class PluginDirectoryScanner : private juce::Thread
{
public:
    PluginDirectoryScanner();
    ~PluginDirectoryScanner() override;

    // Called on the message thread, incrementally.
    // scanning == false marks finish or cancel.
    using ProgressCallback = std::function<void (bool scanning, const std::vector<AvailablePluginInfo>& foundSoFar,
                                                 const std::vector<FailedPluginInfo>& failedSoFar)>;
    void setProgressCallback (ProgressCallback cb) { onProgress = std::move (cb); }

    // Cancels and waits for any running sweep first.
    void startScan (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGood = {},
                    std::vector<FailedPluginInfo> knownFailed = {}, bool retryFailed = false);

    // Tests: one sweep on the calling thread, no callback.
    void scanNow (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGood,
                  std::vector<FailedPluginInfo> knownFailed, bool retryFailed = false);

    [[nodiscard]] const std::vector<AvailablePluginInfo>& getFound() const noexcept { return found; }
    [[nodiscard]] const std::vector<FailedPluginInfo>& getFailed() const noexcept { return failed; }

    // Children launched by the last sweep. Tests use it.
    [[nodiscard]] int getScansLaunched() const noexcept { return scansLaunched; }

private:
    void run() override;
    void sweep();
    void notifyProgress (bool scanning);

    juce::StringArray foldersToScan;
    std::vector<AvailablePluginInfo> knownGood;
    std::vector<FailedPluginInfo> knownFailed;
    bool retryFailedFiles = false;
    std::vector<AvailablePluginInfo> found;
    std::vector<FailedPluginInfo> failed;
    int scansLaunched = 0;
    ProgressCallback onProgress;
    PluginScanner scanner;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginDirectoryScanner)
};

} // namespace loom
