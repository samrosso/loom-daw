#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginVettingCache.h"

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace loom
{

/**
    Scans unknown plugins in a crash-contained child.
    Re-execs Loom with --scan-plugin.

    DESIGN NOTE: the child returns the PluginDescription via file.
    Rescanning in-process froze the UI up to 330 ms.
    A background scan is unsafe: JUCE's VST3 registry is unlocked.
    A file, since a full stdout pipe stalls the child.

    DESIGN NOTE, perf: passes are memoized per instance.
    Binaries swapped mid-session are not rescanned. Failures retry.
    PluginVettingCache carries passes across launches.

    DESIGN NOTE: scanIsolated() blocks up to timeoutMs.
*/
class PluginScanner
{
public:
    // False on crash, non-zero exit or timeout, with errorMessage set.
    // outDescription stays reset if the child reported none.
    // The caller then scans in-process itself.
    [[nodiscard]] bool scanIsolated (const juce::String& pluginPath, const juce::String& formatName,
                                     juce::String& errorMessage, int timeoutMs = 10000,
                                     std::optional<juce::PluginDescription>* outDescription = nullptr);

    // Same isolated gate, also capturing name and vendor.
    // Multi-plugin files give one entry per plugin.
    struct DescribedPlugin
    {
        juce::String identifier, name, vendor;
    };

    // launchFailed is the host's fault, so never record it.
    enum class ScanFailure { none, launchFailed, timedOut, rejected };

    [[nodiscard]] bool scanIsolatedAndDescribe (const juce::String& pluginPath, const juce::String& formatName,
                                                std::vector<DescribedPlugin>& outPlugins,
                                                juce::String& errorMessage, int timeoutMs = 10000,
                                                ScanFailure* failure = nullptr);

    // Null keeps the session-only memo. Shared between scanners.
    void setPersistentVetting (std::shared_ptr<PluginVettingCache> cache)
    {
        const juce::ScopedLock lock (vettedLock);
        persistentVetting = std::move (cache);
    }

private:
    static juce::String currentExecutablePath();

    // Passed format and path keys, with descriptions.
    // Guarded: message and instantiation threads both scan.
    juce::CriticalSection vettedLock;
    std::map<juce::String, std::optional<juce::PluginDescription>> vettedThisSession;
    std::shared_ptr<PluginVettingCache> persistentVetting;
};

} // namespace loom
