#pragma once

#include "ClapPluginFormat.h"
#include "PluginIdentifier.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Thin wrapper around juce::AudioPluginFormatManager — §5.1.

    VST3 (JUCE's own VST3PluginFormat) and CLAP (this project's own
    ClapPluginFormat, §2.2/§7 — see its class comment for why) — AU isn't
    relevant on Windows, the only platform this project currently targets.

    DESIGN NOTE: §5.1's own pseudocode calls
    `formatManager.addDefaultFormats()`, but that method is `= delete`d in
    this JUCE version (juce_audio_processors_headless/format/
    juce_AudioPluginFormatManager.h) — replaced by the free function
    `addDefaultFormatsToManager()` (this project needs the full,
    editor-capable one; `addHeadlessDefaultFormatsToManager()` is the
    editor-less variant meant for command-line hosts, wrong for §5.2's "open
    the plugin's real native GUI" requirement). Confirmed by reading the
    vendored source rather than trusting the guide, same discipline as M4.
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

    // Scans the file behind `path` (a plugin identifier, see
    // PluginIdentifier.h) for the plugin types `formatName` ("VST3" or
    // "CLAP") exposes and instantiates the one the identifier names: an
    // exact fileOrIdentifier match for a "path|clapId" identifier, else the
    // file's first plugin.
    //
    // `knownDescription`, when given and describing this same path and
    // format, is used as is and the scan is skipped. It comes from
    // PluginScanner's isolated child, which already ran that same scan;
    // repeating it here cost up to ~330 ms of message-thread time.
    [[nodiscard]] LoadResult loadPlugin (const juce::String& path, const juce::String& formatName,
                                         double sampleRate, int blockSize,
                                         const juce::PluginDescription* knownDescription = nullptr);

    // Maps a file's extension to the format name loadPlugin()/PluginScanner
    // expect ("VST3"/"CLAP"), or an empty string if the extension isn't one
    // this build hosts. The one place that decision is made, so
    // ProjectController::loadPlugin (which only has a raw path from the
    // FileChooser) and this class agree on it by construction.
    [[nodiscard]] static juce::String formatNameForPath (const juce::String& path);

    // Every plugin type the file behind `path` exposes, in factory order.
    // Each description's fileOrIdentifier is the identifier that loads it.
    [[nodiscard]] std::vector<juce::PluginDescription> findAllTypes (const juce::String& path,
                                                                     const juce::String& formatName);

private:
    [[nodiscard]] juce::AudioPluginFormat* findFormat (const juce::String& formatName) const;

    juce::AudioPluginFormatManager formatManager;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginHost)
};

} // namespace loom
