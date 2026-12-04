#include "PluginDirectoryScanner.h"
#include "PluginHost.h"
#include "PluginIdentifier.h"

#include <juce_events/juce_events.h>

#include <algorithm>

namespace loom
{

namespace
{
    // The root itself is not checked.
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
    // Longer than one file's 10 s scan timeout.
    stopThread (12000);
}

void PluginDirectoryScanner::startScan (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGoodPlugins)
{
    // Stop first: the thread owns the state mutated below.
    stopThread (12000);

    foldersToScan = std::move (folders);
    knownGood = std::move (knownGoodPlugins);
    found.clear();
    startThread();
}

void PluginDirectoryScanner::run()
{
    // Overlapping folders reach files twice.
    // juce::File's == ignores case and separators.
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

            // A bundle's inner binary would list it twice.
            if (isInsideVst3Bundle (file, folder))
                continue;

            if (visited.contains (file))
                continue;
            visited.add (file);

            const auto format = PluginHost::formatNameForPath (file.getFullPathName());
            if (format.isEmpty())
                continue;

            // Bundle-aware.
            const auto fingerprint = fingerprintPluginFile (file);
            const auto fileSize = fingerprint.size;
            const auto modTime = fingerprint.modTimeMs;

            // Reuse results for unchanged files.
            // Multi-plugin files match several entries.
            // Some VST3 bundles report their inner binary.
            // Old caches hold both, so dedupe by sub-id.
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

    // `found` belongs to this thread. The copy crosses over.
    juce::MessageManager::callAsync ([cb = onProgress, scanning, snapshot = found]
    {
        cb (scanning, snapshot);
    });
}

} // namespace loom
