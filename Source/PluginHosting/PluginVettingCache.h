#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <map>
#include <optional>

namespace loom
{

// What "this plugin file hasn't changed" is judged by: size plus last-
// modified time (ms since epoch). For a VST3 bundle directory this is the
// inner binary (Contents/x86_64-win/<bundle name>), not the folder: a folder
// has no size, and an installer that overwrites the DLL in place doesn't
// touch the folder's own timestamp. Falls back to the path itself when there
// is no such binary. Takes a bare path, not a "path|clapId" identifier.
struct PluginFileFingerprint
{
    juce::int64 size = 0;
    juce::int64 modTimeMs = 0;

    bool operator== (const PluginFileFingerprint& o) const { return size == o.size && modTimeMs == o.modTimeMs; }
    bool operator!= (const PluginFileFingerprint& o) const { return ! operator== (o); }
};

[[nodiscard]] PluginFileFingerprint fingerprintPluginFile (const juce::File& file);

/**
    Persists PluginScanner::scanIsolated()'s pass results across launches.

    DESIGN NOTE (perf): scanIsolated()'s session memo used to be the only
    record of a vetted plugin, so every launch re-ran one isolated child per
    distinct plugin file the moment a project opened (~1s each, measured;
    reloadLivePluginNodes() does it on the message thread). This keeps each
    pass keyed by (format, path) with the file's fingerprint and the
    PluginDescription the child reported. A later scanIsolated() of the same
    unchanged file trusts it without a child. Same rule the folder sweep's
    skip-cache already used for listing (PluginDirectoryScanner): a changed
    or never-passed file always gets a real isolated scan, and failures are
    never stored.

    The trade this makes is new for *loading*: a file that passed once is
    then loaded in-process without a fresh child. A plugin that starts
    crashing without its binary changing (a missing license, a removed
    dependency DLL) would take the app down instead of a child. Guard: a
    session marker file sits beside the store while any instance is alive and
    is removed by the destructor. If a launch finds the marker still there,
    the last session did not exit cleanly, so the whole store is discarded
    and every plugin is re-vetted by a child that launch. One crash costs one
    slow launch, never a crash loop.

    Thread-safe: shared by ProjectController's scanner (message thread) and
    PluginInstantiationWorker's (its own thread).
*/
class PluginVettingCache
{
public:
    // Real per-machine location: userApplicationDataDirectory/Loom/PluginVetting.xml.
    PluginVettingCache();

    // Tests: an explicit store file, with its marker beside it.
    explicit PluginVettingCache (juce::File storeFile);

    ~PluginVettingCache();

    // Set when an existing marker made the constructor discard the store.
    [[nodiscard]] bool discardedAfterUncleanExit() const noexcept { return discarded; }

    // Engaged only if (format, path) passed before and the file's current
    // fingerprint still matches. The inner optional is the description the
    // child reported back then, which can itself be empty.
    [[nodiscard]] std::optional<std::optional<juce::PluginDescription>>
        lookup (const juce::String& formatName, const juce::String& pluginPath) const;

    void recordPass (const juce::String& formatName, const juce::String& pluginPath,
                     const std::optional<juce::PluginDescription>& description);

    void forget (const juce::String& formatName, const juce::String& pluginPath);

private:
    struct Entry
    {
        PluginFileFingerprint fingerprint;
        std::optional<juce::PluginDescription> description;
    };

    static juce::File defaultStoreFile();
    static juce::String keyFor (const juce::String& formatName, const juce::String& pluginPath);
    static PluginFileFingerprint fingerprintForIdentifier (const juce::String& pluginPath);

    void loadLocked();
    void saveLocked() const;

    const juce::File file;
    const juce::File marker;
    bool discarded = false;

    juce::CriticalSection lock;
    std::map<juce::String, Entry> entries;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginVettingCache)
};

} // namespace loom
