#include "PluginDirectoryScanner.h"
#include "PluginHost.h"
#include "PluginIdentifier.h"

#include <juce_events/juce_events.h>

#include <algorithm>

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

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

    // Resolves junctions, symlinks and 8.3 names.
    // Falls back to the path as given.
    juce::File finalPathOf (const juce::File& file)
    {
       #if JUCE_WINDOWS
        const auto handle = CreateFileW (file.getFullPathName().toWideCharPointer(), 0,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return file;

        wchar_t buffer[2048] {};
        const auto length = GetFinalPathNameByHandleW (handle, buffer, (DWORD) std::size (buffer), FILE_NAME_NORMALIZED);
        CloseHandle (handle);

        if (length == 0 || length >= std::size (buffer))
            return file;

        juce::String path (buffer);
        if (path.startsWith ("\\\\?\\UNC\\"))
            path = "\\\\" + path.substring (8);
        else if (path.startsWith ("\\\\?\\"))
            path = path.substring (4);

        return juce::File::isAbsolutePath (path) ? juce::File (path) : file;
       #else
        return file.getLinkedTarget();
       #endif
    }

    const FailedPluginInfo* findFailure (const std::vector<FailedPluginInfo>& list, const juce::File& file)
    {
        const auto it = std::find_if (list.begin(), list.end(), [&] (const FailedPluginInfo& f)
                                      { return juce::File (f.path) == file; });
        return it != list.end() ? &*it : nullptr;
    }
}

PluginDirectoryScanner::PluginDirectoryScanner() : juce::Thread ("Loom Plugin Scan") {}

PluginDirectoryScanner::~PluginDirectoryScanner()
{
    // Longer than one file's 10 s scan timeout.
    stopThread (12000);
}

void PluginDirectoryScanner::startScan (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGoodPlugins,
                                        std::vector<FailedPluginInfo> knownFailedPlugins, bool retryFailed)
{
    // Stop first: the thread owns the state mutated below.
    stopThread (12000);

    foldersToScan = std::move (folders);
    knownGood = std::move (knownGoodPlugins);
    knownFailed = std::move (knownFailedPlugins);
    retryFailedFiles = retryFailed;
    startThread();
}

void PluginDirectoryScanner::scanNow (juce::StringArray folders, std::vector<AvailablePluginInfo> knownGoodPlugins,
                                      std::vector<FailedPluginInfo> knownFailedPlugins, bool retryFailed)
{
    stopThread (12000);

    foldersToScan = std::move (folders);
    knownGood = std::move (knownGoodPlugins);
    knownFailed = std::move (knownFailedPlugins);
    retryFailedFiles = retryFailed;
    sweep();
}

void PluginDirectoryScanner::run()
{
    sweep();
    if (! threadShouldExit())
        notifyProgress (false);
}

void PluginDirectoryScanner::sweep()
{
    found.clear();
    failed.clear();
    scansLaunched = 0;

    // Keyed by final path: overlapping folders and links
    // reach one file under several names.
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

            const auto finalPath = finalPathOf (file);
            if (visited.contains (finalPath))
                continue;
            visited.add (finalPath);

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

            const auto* previous = findFailure (knownFailed, file);
            const bool unchangedFailure = previous != nullptr && previous->fileSize == fileSize
                                          && previous->modificationTimeMs == modTime;

            if (unchangedFailure && previous->isSticky() && ! retryFailedFiles)
            {
                failed.push_back (*previous);
                continue;
            }

            ++scansLaunched;
            std::vector<PluginScanner::DescribedPlugin> plugins;
            juce::String error;
            auto failure = PluginScanner::ScanFailure::none;
            if (scanner.scanIsolatedAndDescribe (file.getFullPathName(), format, plugins, error, 10000, &failure))
            {
                for (const auto& p : plugins)
                    addOnce ({ p.identifier, p.name, p.vendor, format, fileSize, modTime });
                notifyProgress (true);
                continue;
            }

            juce::Logger::writeToLog ("PluginDirectoryScanner: skipping unusable plugin - " + error
                                      + " (" + file.getFullPathName() + ")");

            if (failure == PluginScanner::ScanFailure::launchFailed)
            {
                if (previous != nullptr)
                    failed.push_back (*previous);
                continue;
            }

            FailedPluginInfo record;
            record.path = file.getFullPathName();
            record.format = format;
            record.reason = error;
            record.fileSize = fileSize;
            record.modificationTimeMs = modTime;
            record.rejected = failure != PluginScanner::ScanFailure::timedOut;
            if (! record.rejected)
                record.timeouts = (unchangedFailure ? previous->timeouts : 0) + 1;
            failed.push_back (record);
        }
    }
}

void PluginDirectoryScanner::notifyProgress (bool scanning)
{
    if (onProgress == nullptr || ! isThreadRunning())
        return;

    // `found` belongs to this thread. The copy crosses over.
    juce::MessageManager::callAsync ([cb = onProgress, scanning, snapshot = found, failedSnapshot = failed]
    {
        cb (scanning, snapshot, failedSnapshot);
    });
}

} // namespace loom
