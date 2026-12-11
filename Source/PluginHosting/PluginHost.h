#pragma once

#include "ClapPluginFormat.h"
#include "PluginIdentifier.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Thin wrapper around AudioPluginFormatManager. VST3 and CLAP.

    DESIGN NOTE: uses addDefaultFormatsToManager().
    The member addDefaultFormats() is deleted in this JUCE.
    The headless variant has no editors.
*/
class PluginHost
{
public:
    PluginHost();

    struct LoadResult
    {
        std::unique_ptr<juce::AudioPluginInstance> instance;
        juce::PluginDescription description;
        juce::String error;   // non-empty iff instance == nullptr
    };

    // `path` is a plugin identifier. Bare paths mean first plugin.
    // A matching knownDescription skips the scan.
    // The scan can cost 330 ms on the message thread.
    [[nodiscard]] LoadResult loadPlugin (const juce::String& path, const juce::String& formatName,
                                         double sampleRate, int blockSize,
                                         const juce::PluginDescription* knownDescription = nullptr);

    // "VST3", "CLAP", or empty if unhosted.
    [[nodiscard]] static juce::String formatNameForPath (const juce::String& path);

    // VST3 and CLAP spec install folders plus CLAP_PATH.
    // Only folders that exist, deduplicated. Empty format means both.
    [[nodiscard]] static juce::StringArray standardPluginFolders (const juce::String& formatName = {});

    // In factory order. fileOrIdentifier loads each one.
    [[nodiscard]] std::vector<juce::PluginDescription> findAllTypes (const juce::String& path,
                                                                     const juce::String& formatName);

private:
    [[nodiscard]] juce::AudioPluginFormat* findFormat (const juce::String& formatName) const;

    juce::AudioPluginFormatManager formatManager;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginHost)
};

} // namespace loom
