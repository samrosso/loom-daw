#include "PluginDirectoryScanner.h"
#include "PluginHost.h"
#include "PluginIdentifier.h"

#include <juce_events/juce_events.h>

#include <algorithm>

namespace loom
{

namespace
{
    // True when some folder between `file` and the sweep root is a .vst3
    // bundle. The root itself is not checked.
    bool isInsideVst3Bundle (const juce::File& file, const juce::File& root)
    {
        for (auto dir = file.getParentDirectory(); dir != root && dir.isAChildOf (root); dir = dir.getParentDirectory())
            if (dir.hasFileExtension (".vst3"))
                return true;

        return false;
    }
}

PluginDirectoryScanner::PluginDirectoryScanner() : juce::Thread ("Loom Plugin Scan") {}

PluginDirectoryScanner::~PluginDirectoryScanner()
{
    // Generous timeout: a sweep can be blocked inside a single file's
    // isolated scan (scanIsolatedAndDescribe's own timeoutMs, default
    // 10s) when shutdown happens to land mid-file — see run()'s
    // threadShouldExit() checks for the between-files cancellation path.
    stopThread (12000);
}

void PluginDirectoryScanner::startScan (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGoodPlugins)
{
    // Cancel and wait for any sweep already in flight before mutating
    // foldersToScan/knownGood/found out from under it — all three are only
    // ever touched from this thread once started, never concurrently with a
    // running scan.
    stopThread (12000);

    foldersToScan = std::move (folders);
    knownGood = std::move (knownGoodPlugins);
    found.clear();
    startThread();
}

void PluginDirectoryScanner::run()
{
    // Overlapping folders (a folder and its subfolder, or one folder
    // spelled two ways) reach the same file more than once. juce::File's
    // == ignores case and separators here, so each file is swept once.
    juce::Array<juce::File> visited;

    for (const auto& folderPath : foldersToScan)
    {
        if (threadShouldExit())
            return;

        const juce::File folder (folderPath);
        if (! folder.isDirectory())
            continue;

        const auto candidates = folder.findChildFiles (juce::File::findFilesAndDirectories, true, "*.vst3;*.clap");

        for (const auto& file : candidates)
        {
            if (threadShouldExit())
                return;

            // A bundle's own binary (Foo.vst3\Contents\x86_64-win\Foo.vst3)
            // matches the wildcard too. It's the same plugin as the bundle,
            // so scanning it costs a second child and lists it twice.
            if (isInsideVst3Bundle (file, folder))
                continue;

            if (visited.contains (file))
                continue;
            visited.add (file);

            const auto format = PluginHost::formatNameForPath (file.getFullPathName());
            if (format.isEmpty())
                continue;

            // Bundle-aware: see fingerprintPluginFile.
            const auto fingerprint = fingerprintPluginFile (file);
            const auto fileSize = fingerprint.size;
            const auto modTime = fingerprint.modTimeMs;

            // Skip-cache: a file that's bit-for-bit the same as when it was
            // last actually verified (same path, size, and mtime) doesn't
            // need another isolated child-process re-scan — trust the
            // previously-recorded result. Anything new, changed, or
            // previously-failed (failures are never stored in knownGood)
            // still always goes through a real scan below.
            // A multi-plugin file has one entry per plugin, all keyed to
            // the same file, so every match is reused. Some VST3 bundles
            // report their inner binary as the identifier, so an entry
            // inside this bundle counts as this file too; without that,
            // those bundles never hit and were re-scanned every launch.
            // One entry per sub-plugin of this file. An old cache can hold
            // both the bundle path and its inner binary for one plugin;
            // both match above, so without this the duplicate never heals.
            juce::StringArray seenSubIds;
            const auto addOnce = [&] (const AvailablePluginInfo& info)
            {
                const auto subId = PluginIdentifier::parse (info.identifier).subId;
                if (seenSubIds.contains (subId))
                    return;
                seenSubIds.add (subId);
                found.push_back (info);
            };

            bool reusedCache = false;
            for (const auto& p : knownGood)
            {
                const juce::File cachedFile (PluginIdentifier::parse (p.identifier).path);
                if ((cachedFile == file || cachedFile.isAChildOf (file))
                    && p.fileSize == fileSize && p.modificationTimeMs == modTime)
                {
                    addOnce (p);
                    reusedCache = true;
                }
            }

            if (reusedCache)
            {
                notifyProgress (true);
                continue;
            }

            std::vector<PluginScanner::DescribedPlugin> plugins;
            juce::String error;
            if (scanner.scanIsolatedAndDescribe (file.getFullPathName(), format, plugins, error))
            {
                for (const auto& p : plugins)
                    addOnce ({ p.identifier, p.name, p.vendor, format, fileSize, modTime });
                notifyProgress (true);
            }
            else
            {
                juce::Logger::writeToLog ("PluginDirectoryScanner: skipping unusable plugin - " + error
                                          + " (" + file.getFullPathName() + ")");
            }
        }
    }

    notifyProgress (false);
}

void PluginDirectoryScanner::notifyProgress (bool scanning)
{
    if (onProgress == nullptr)
        return;

    // `found` is only ever touched from this background thread, so copying
    // it here (still on this thread) needs no lock — the copy is what
    // crosses over to the message thread, not the member itself.
    juce::MessageManager::callAsync ([cb = onProgress, scanning, snapshot = found]
    {
        cb (scanning, snapshot);
    });
}

} // namespace loom
