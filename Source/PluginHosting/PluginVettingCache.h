#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <map>
#include <optional>

namespace loom
{

// Size and mtime tell whether a plugin file changed.
// VST3 bundles use the inner binary, not the folder.
// In-place installs don't touch the folder timestamp.
// Takes a bare path, not "path|clapId".
struct PluginFileFingerprint
{
    juce::int64 size = 0;
    juce::int64 modTimeMs = 0;

    bool operator== (const PluginFileFingerprint& o) const { return size == o.size && modTimeMs == o.modTimeMs; }
    bool operator!= (const PluginFileFingerprint& o) const { return ! operator== (o); }
};

[[nodiscard]] PluginFileFingerprint fingerprintPluginFile (const juce::File& file);

/**
    Persists scanIsolated() passes across launches.

    DESIGN NOTE, perf: saves about 1 s per plugin each launch.
    Changed files are rescanned. Failures are never stored.

    A trusted file loads in-process without a fresh scan.
    It could crash without its binary changing.
    So a marker file exists while any instance lives.
    A leftover marker discards the whole store.

    Thread-safe: shared by two scanner threads.
*/
class PluginVettingCache
{
public:
    // Real per-machine location: userApplicationDataDirectory/Loom/PluginVetting.xml.
    PluginVettingCache();

    // Tests: an explicit store file, with its marker beside it.
    explicit PluginVettingCache (juce::File storeFile);

    ~PluginVettingCache();

    // True if a leftover marker discarded the store.
    [[nodiscard]] bool discardedAfterUncleanExit() const noexcept { return discarded; }

    // Outer: passed and unchanged. Inner may be empty.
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
