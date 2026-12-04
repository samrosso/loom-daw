#pragma once

#include "PluginScanner.h"
#include "PluginVettingCache.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// One entry in the in-memory plugin catalogue built by a folder sweep.
// `identifier` is the plugin's file path, or "path|clapId" for one plugin of
// a multi-plugin .clap (PluginIdentifier.h) — the same string
// NodeDescriptor::pluginIdentifier stores once instantiated (see
// ProjectController::instantiatePlugin), so the frontend can pass it
// straight back unchanged.
//
// `fileSize`/`modificationTimeMs` are the candidate file's size and last-
// modified time (milliseconds since epoch, juce::Time::toMilliseconds();
// for a VST3 bundle, its inner binary's, see fingerprintPluginFile())
// *at the moment it was last actually verified* by an isolated scan — not
// live filesystem state. PluginDirectoryScanner compares these against the
// real file on the next sweep to decide whether a fresh isolated re-scan
// can be skipped (see its class comment); PluginCache persists them so the
// skip works across launches too, not just within one.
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
    Background sweep of user-configured folders for installed VST3/CLAP
    plugins — §8, M10 polish.

    A folder-discovered file is exactly as unvetted as a file the user picks
    by hand, so this never touches a candidate plugin in this process — every
    file goes through the same isolated child-process gate M6's PluginScanner
    already established (scanIsolatedAndDescribe(), one child process per
    file). Runs on its own background juce::Thread, one file at a time,
    sequentially: batching several files into one child process would save
    process-spawn overhead but would also mean one bad plugin takes out every
    file queued after it in the same batch, which trades away the actual
    guarantee this exists for. Not a real cost for how few plugins a single
    machine has installed.

    This class itself keeps no on-disk cache — `MainComponent` layers a
    persisted one (`PluginCache`) on top of this at the `availablePlugins`
    level: it seeds the picker from last session's result before a sweep
    even starts, and this class's incremental `found` reports are merged
    into that, not treated as the whole picture, until a sweep actually
    completes — see `PluginCache`'s and `MainComponent`'s own comments.

    `startScan` takes that same last-known catalogue as `knownGood` and uses
    it as a skip-cache: if a candidate file's current size + modification
    time match what was recorded the last time it was actually verified, the
    isolated child-process re-scan is skipped entirely and the cached
    name/vendor/format are trusted as-is. Anything not in `knownGood`, or
    whose size/mtime has moved since, still always goes through a real
    isolated scan — this only ever skips re-verifying a file that is
    bit-for-bit the same binary already proven safe, never a first-time or
    changed one, so the M6 "never touch an unvetted binary in-process"
    guarantee is untouched. A previously-*failed* file is never in
    `knownGood` (only successes are recorded), so a bad/crashing plugin is
    always retried every sweep rather than permanently skipped.
*/
class PluginDirectoryScanner : private juce::Thread
{
public:
    PluginDirectoryScanner();
    ~PluginDirectoryScanner() override;

    // Called on the message thread (never from the background thread
    // directly — see notifyProgress()) every time a new plugin is found,
    // and once more with `scanning == false` when the sweep finishes or is
    // cancelled. Incremental rather than only-at-the-end so the Settings
    // panel/plugin picker can show live progress instead of a long silent
    // pause.
    using ProgressCallback = std::function<void (bool scanning, const std::vector<AvailablePluginInfo>& foundSoFar)>;
    void setProgressCallback (ProgressCallback cb) { onProgress = std::move (cb); }

    // Cancels and waits for any sweep already running (safe to call
    // immediately again afterward), then starts a fresh one over `folders`.
    // `knownGood` is the last-known catalogue (typically PluginCache's
    // load() result / PluginBridge's current availablePlugins) — see the
    // class comment's "skip-cache" paragraph for how it's used to avoid
    // redundant isolated re-scans of unchanged files.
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
